#include "Field/FieldScene.h"
#include "Graphics/TextureRegion.h"
#include "Scene/FieldDrawBuilder.h"
#include "Scene/SpriteFrameDraw.h"

#include <algorithm>
#include <limits>
#include <cstdlib>

namespace Weltall
{
	namespace
	{
		bool IsWithinJump(const std::array<int32, 3>& A, const std::array<int32, 3>& B)
		{
			for (std::size_t Axis = 0; Axis < 3; ++Axis)
			{
				if (std::abs(A[Axis] - B[Axis]) > FieldJumpDistance)
				{
					return false;
				}
			}
			return true;
		}

		/** How far past either side of the original's screen the panorama goes on, for wider views. */
		constexpr int32 BackdropBeyond = FieldBackdropWidth;
		/** The view depth the panorama is drawn at: past anything the ordering tables sort. */
		constexpr float BackdropDepth = 65536.0f;

		uint32 PackClampedTexel(int32 U, int32 V)
		{
			return static_cast<uint32>(std::clamp(U, 0, 255)) | static_cast<uint32>(std::clamp(V, 0, 255)) << 8;
		}

		/** The whole cell a character's quad shows some or all rows of. */
		FTextureRegion SpriteCellOf(const FSpriteQuad& Quad, uint32 View)
		{
			const bool bPart = Quad.CellV1 > Quad.CellV0;
			const auto Texel = [](int32 Value) { return static_cast<uint8>(std::clamp(Value, 0, 255)); };
			return TextureRegionBetween(View, Texel(std::min(Quad.U0, Quad.U1)), Texel(bPart ? Quad.CellV0 : std::min(Quad.V0, Quad.V1)),
				Texel(std::max(Quad.U0, Quad.U1) - 1), Texel((bPart ? Quad.CellV1 : std::max(Quad.V0, Quad.V1)) - 1));
		}

		uint32 PackRgb(uint8 R, uint8 G, uint8 B)
		{
			return static_cast<uint32>(R) | static_cast<uint32>(G) << 8 | static_cast<uint32>(B) << 16;
		}

		FFloat3 ToVector(const FGteVector& Vertex)
		{
			return FFloat3(Vertex[0], Vertex[1], Vertex[2]);
		}
	}

	FFloat3 FieldCharacterOffset(const FFieldCharacterView& Character, const FFieldFrame* Previous, const FViewBlend& Views)
	{
		if (Previous == nullptr)
		{
			return {};
		}
		for (const FFieldCharacterView& Before : Previous->Characters)
		{
			if (Before.BlendKey == Character.BlendKey)
			{
				if (!IsWithinJump(Before.World, Character.World))
				{
					return {};
				}
				return (FFloat3(Views.Carry.Place(Before.Origin)) - FFloat3(Character.Origin)) * (1.0f - Views.Alpha);
			}
		}
		return {};
	}

	namespace
	{
		/** The particle of the tick before this one continues: the same effect's, emitter's and place's, one tick older. */
		const FFieldParticleQuad* ParticleBefore(const FFieldParticleQuad& Particle, const FFieldFrame* Previous)
		{
			if (Previous == nullptr)
			{
				return nullptr;
			}
			for (const FFieldParticleQuad& Before : Previous->Particles)
			{
				if (Before.BlendKey == Particle.BlendKey)
				{
					return Before.Life == Particle.Life + 1 && IsWithinJump(Before.World, Particle.World) ? &Before : nullptr;
				}
			}
			return nullptr;
		}

		/** Which of the scene's joins hold in a drawn frame: those of models standing as built in the tick drawn and in the one it is drawn from. */
		struct FJoinsHeld
		{
			const FFieldFrame& Latest;
			const FFieldFrame* Previous = nullptr;

			bool Stands(uint32 Object) const
			{
				return Latest.Scenery.Objects[Object].bAsBuilt && (Previous == nullptr || Previous->Scenery.Objects[Object].bAsBuilt);
			}

			bool Holds(const FFieldSceneJoin& Join) const { return Stands(Join.Object) && Stands(Join.Anchor); }
		};

		/** The joins as a frame drawn Alpha of the way from Previous holds them; the tick before counts only where it is the same scene's. */
		FJoinsHeld JoinsHeld(const FFieldFrame& Latest, const FFieldFrame* Previous)
		{
			return {Latest, Previous != nullptr && Previous->Scenery.Objects.size() == Latest.Scenery.Objects.size() ? Previous : nullptr};
		}

		/**
		 * A copy of the mesh's polygon as dynamic corners: its model's vertices as VertexAt gives them, its texels scrolled.
		 * With Held, a corner whose join holds is the model's it is joined to, as in the mesh.
		 */
		template <typename TVertexAt>
		void AddChangedPolygon(const FFieldScene& Scene, uint32 Index, const TVertexAt& VertexAt, uint8 ScrollU, uint8 ScrollV,
			const FJoinsHeld* Held, const FFieldSceneMesh& Mesh, FFieldSceneDraw& Draw)
		{
			const FFieldScenePolygon& Polygon = Scene.Polygons[Index];
			const FMdlPrimitive& Primitive = Scene.PrimitiveOf(Polygon);
			const FMdlPrimitiveTraits& Traits = Primitive.Traits();
			const uint32 Dynamic = Mesh.Polygons() + static_cast<uint32>(Draw.DynamicPolygons.size());
			const uint32 First = static_cast<uint32>(Draw.DynamicCorners.size());
			Draw.Redirects[Index] = First;
			// The picture of a whole surface keeps its place on the polygon however its vertices move; scrolled, it draws its own texels.
			const FFieldScenePolygonState& Meshed = Mesh.States()[Index];
			const bool bSurface = FDrawnPicture::IsView(Meshed.Texture) && ScrollU == 0 && ScrollV == 0;
			uint32 LowU = 255, LowV = 255, HighU = 0, HighV = 0;
			const uint32 Count = Traits.Corners == 4 ? QuadCorners : 3;
			for (uint32 At = 0; At < Count; ++At)
			{
				const std::size_t Corner = static_cast<std::size_t>(QuadTriangleCorners[At]);
				const FMdlUv& Uv = Primitive.Uvs[Corner];
				// The scroll wraps each corner within the page before the GPU interpolates between them.
				const uint32 U = static_cast<uint8>(Uv.U + ScrollU);
				const uint32 V = static_cast<uint8>(Uv.V + ScrollV);
				const uint16 Number = Primitive.Vertices[Corner];
				FFieldSceneCorner& Out = Draw.DynamicCorners.emplace_back();
				Out.Position = VertexAt(Number);
				Out.TexCoord = bSurface ? Mesh.CornerTexel(Mesh.FirstCorner(Index) + At) : FFloat2(static_cast<float>(U), static_cast<float>(V));
				Out.Polygon = Dynamic;
				Out.Object = Polygon.Object;
				Out.Corner = Traits.bGouraud ? static_cast<uint32>(Corner) : 0;
				if (const FFieldSceneJoin* Join = Held != nullptr ? Scene.JoinOf(Polygon.Object, Number) : nullptr; Join != nullptr && Held->Holds(*Join))
				{
					Out.Position = FFloat3(Join->Point);
					Out.Object = Join->Anchor;
				}
				LowU = std::min(LowU, U);
				LowV = std::min(LowV, V);
				HighU = std::max(HighU, U);
				HighV = std::max(HighV, V);
			}
			FFieldScenePolygonState& State = Draw.DynamicPolygons.emplace_back();
			State.Texture = NoTextureView;
			if (bSurface)
			{
				State = Meshed;
			}
			else if (Traits.bTextured)
			{
				State.Texture = PackTextureView(Polygon.Page, Polygon.Clut);
				State.Flags = Primitive.IsRawTexture() ? FieldPolygonFlags::Raw : 0;
				State.TexelMin = LowU | LowV << 8;
				State.TexelMax = HighU | HighV << 8;
			}
			const FSceneColors Colors = Draw.Colors[Index];
			Draw.Colors.push_back(Colors);
		}
	}

	void AddFieldCharacterQuads(const FFieldFrame& Latest, const FFieldFrame* Previous, const FViewBlend& Views,
		const FFieldSceneMesh& Mesh, FFieldSceneDraw& Draw, IScenePictures* Packs, const FVram* SpriteVram, bool bSoftShadows)
	{
		struct FPlacement
		{
			uint32 Object;
			FFloat3 Offset;
		};
		std::vector<FPlacement> Placements;
		Draw.FirstSpriteRow = static_cast<int32>(Draw.Objects.size());
		for (const FFieldCharacterView& Character : Latest.Characters)
		{
			const FFloat3 Offset = FieldCharacterOffset(Character, Previous, Views);
			if (Character.bOnFloor)
			{
				Placements.push_back({Mesh.ViewSpaceObject(), Offset});
				continue;
			}
			const FFloat3 Origin(Character.Origin);
			const FFloat3 At = Origin + Offset;
			Placements.push_back({static_cast<uint32>(Draw.Objects.size() / 3), -Origin});
			Draw.Objects.emplace_back(1.0f, 0.0f, 0.0f, At.X);
			Draw.Objects.emplace_back(0.0f, 1.0f, 0.0f, At.Y);
			Draw.Objects.emplace_back(0.0f, 0.0f, 1.0f, At.Z);
		}
		FSpriteFrameDrawer Frames(Draw, Packs, SpriteVram);
		for (const FFieldCharacterQuad& Entry : Latest.Quads)
		{
			const FSpriteQuad& Quad = Entry.Quad;
			const FPlacement& Place = Placements[Entry.Character];
			const uint32 Polygon = Mesh.Polygons() + static_cast<uint32>(Draw.DynamicPolygons.size());
			// A floor shadow to be blurred is drawn broader, with room about its texels for the blur.
			const bool bSoft = bSoftShadows && Latest.Characters[Entry.Character].bOnFloor;
			const float Broader = bSoft ? 2.1f : 1.0f;
			const float Room = bSoft ? 1.375f : 1.0f;
			FFloat3 Middle;
			for (std::size_t Corner = 0; Corner < 4; ++Corner)
			{
				Middle = Middle + FFloat3(Quad.ViewCorner(Corner)) * 0.25f;
			}
			const float MiddleU = 0.5f * static_cast<float>(Quad.U0 + Quad.U1);
			const float MiddleV = 0.5f * static_cast<float>(Quad.V0 + Quad.V1);
			for (const int32 Corner : QuadTriangleCorners)
			{
				FFieldSceneCorner& Out = Draw.DynamicCorners.emplace_back();
				Out.Position = Middle + (FFloat3(Quad.ViewCorner(static_cast<std::size_t>(Corner))) - Middle) * Broader + Place.Offset;
				Out.TexCoord = FFloat2(MiddleU + (static_cast<float>((Corner & 1) != 0 ? Quad.U1 : Quad.U0) - MiddleU) * Room,
					MiddleV + (static_cast<float>((Corner & 2) != 0 ? Quad.V1 : Quad.V0) - MiddleV) * Room);
				Out.Polygon = Polygon;
				Out.Object = Place.Object;
				Out.Corner = 0;
			}
			FFieldScenePolygonState& State = Draw.DynamicPolygons.emplace_back();
			// A sprite's parts may lie in VRAM's port rows (a pilot's stand-in).
			State.Texture = PackTextureView(FTexturePage::FromPortAttribute(Quad.TexturePage), FClutPosition::FromPortAttribute(Quad.Clut));
			State.Flags = FieldPolygonFlags::Sprite | ((Quad.ColorCode >> 24 & 1) != 0 ? FieldPolygonFlags::Raw : 0);
			if (!Latest.Characters[Entry.Character].bOnFloor)
			{
				State.Flags |= FieldPolygonFlags::AtEntry(Quad.OtIndex);
			}
			if (bSoft)
			{
				State.Flags |= FieldPolygonFlags::SoftShadow;
			}
			// The quads map their texels edge to edge: the last texel is one before the far edge.
			State.TexelMin = PackClampedTexel(std::min(Quad.U0, Quad.U1), std::min(Quad.V0, Quad.V1));
			State.TexelMax = PackClampedTexel(std::max(Quad.U0, Quad.U1) - 1, std::max(Quad.V0, Quad.V1) - 1);
			const int32 Cell = static_cast<int32>(Draw.SpriteCells.size());
			Draw.SpriteCells.push_back(SpriteCellOf(Quad, State.Texture));
			const uint32 Color = Quad.ColorCode & 0xFFFFFF;
			Draw.Colors.emplace_back(Color, Color, Color, Color);
			const FFieldCharacterView& Character = Latest.Characters[Entry.Character];
			if (!Character.bOnFloor)
			{
				Frames.AddPart(Entry.Character, Quad, Cell);
			}
		}
		for (std::size_t Number = 0; Number < Latest.Characters.size(); ++Number)
		{
			const FFieldCharacterView& Character = Latest.Characters[Number];
			if (Character.UncutCount != 0)
			{
				Frames.SetCut(static_cast<uint32>(Number), {std::span(Latest.UncutParts).subspan(Character.FirstUncut, Character.UncutCount),
					static_cast<float>(Character.ClipLine), Character.Clip == ESpriteClip::KeepAbove});
			}
		}
		Frames.Finish();
	}

	void AddFieldOccluders(const FFieldScene& Scene, const FFieldSceneMesh& Mesh, FFieldSceneDraw& Draw)
	{
		const FFloat3 Up = Draw.FloorUp;
		if (Up.IsZero())
		{
			return;
		}
		// An order's entry may carry SolidCorner beside its corner's number.
		const auto CornerAt = [&Mesh, &Draw](uint32 Index) -> const FFieldSceneCorner&
		{ Index &= ~FFieldSceneDraw::SolidCorner; return Index < Mesh.Corners() ? Mesh.CornerList()[Index] : Draw.DynamicCorners[Index - Mesh.Corners()]; };
		const auto ViewOf = [&Draw, &CornerAt](uint32 Index)
		{
			const FFieldSceneCorner& Corner = CornerAt(Index);
			const FFloat4* Rows = &Draw.Objects[3 * static_cast<std::size_t>(Corner.Object)];
			const FFloat3& At = Corner.Position;
			return FFloat3(Rows[0].X * At.X + Rows[0].Y * At.Y + Rows[0].Z * At.Z + Rows[0].W,
				Rows[1].X * At.X + Rows[1].Y * At.Y + Rows[1].Z * At.Z + Rows[1].W,
				Rows[2].X * At.X + Rows[2].Y * At.Y + Rows[2].Z * At.Z + Rows[2].W);
		};
		// Only faces steeper than a bank of ground: what is flatter is ground, a slope or a roof, and darkens nothing.
		const auto Add = [&](uint32 A, uint32 B, uint32 C)
		{
			const FFloat3 First = ViewOf(A);
			const FFloat3 One = ViewOf(B) - First;
			const FFloat3 Two = ViewOf(C) - First;
			const FFloat3 Normal(One.Y * Two.Z - One.Z * Two.Y, One.Z * Two.X - One.X * Two.Z, One.X * Two.Y - One.Y * Two.X);
			const float Along = Normal.X * Up.X + Normal.Y * Up.Y + Normal.Z * Up.Z;
			const float Square = Normal.X * Normal.X + Normal.Y * Normal.Y + Normal.Z * Normal.Z;
			if (Square > 0.0f && Along * Along < 0.3f * Square)
			{
				Draw.OccluderOrder.insert(Draw.OccluderOrder.end(), {A, B, C});
			}
		};
		const uint32 Scenery = static_cast<uint32>(Scene.Polygons.size());
		for (uint32 Polygon = 0; Polygon < Scenery; ++Polygon)
		{
			const FFieldScenePolygon& Source = Scene.Polygons[Polygon];
			const FFieldSceneObject& Object = Scene.Objects[Source.Object];
			if (Object.bHidden || Object.bBackground || Object.bPicture || Scene.PrimitiveOf(Source).IsSemiTransparent())
			{
				continue;
			}
			const bool bRedirected = Polygon < Draw.Redirects.size() && Draw.Redirects[Polygon] != FFieldSceneDraw::NoRedirect;
			const uint32 FirstOf = bRedirected ? Mesh.Corners() + Draw.Redirects[Polygon] : Mesh.FirstCorner(Polygon);
			for (uint32 At = FirstOf; At + 2 < FirstOf + Mesh.CornerCount(Polygon); At += 3)
			{
				Add(At, At + 1, At + 2);
			}
		}
		for (const FFieldDrawRun& Run : Draw.Runs)
		{
			if (Run.Depth == EFieldRunDepth::None || Run.Depth == EFieldRunDepth::OutsideMask || Run.Depth == EFieldRunDepth::PushedBack
				|| Run.Pass == static_cast<uint8>(EFieldPass::SemiTransparentTexels) || Run.Pass == static_cast<uint8>(EFieldPass::BlendAll))
			{
				continue;
			}
			for (uint32 At = Run.FirstVertex; At + 2 < Run.FirstVertex + Run.VertexCount; At += 3)
			{
				const uint32 Polygon = CornerAt(Draw.Order[At]).Polygon;
				if (Polygon < Scenery)
				{
					continue;
				}
				const FFieldScenePolygonState& State = Polygon < Mesh.Polygons() ? Mesh.States()[Polygon] : Draw.DynamicPolygons[Polygon - Mesh.Polygons()];
				if ((State.Flags & FieldPolygonFlags::Sprite) == 0)
				{
					Add(Draw.Order[At], Draw.Order[At + 1], Draw.Order[At + 2]);
				}
			}
		}
	}

	void AddFieldShadowCasters(const FFieldScene& Scene, const FFieldFrame& Latest, const FFieldSceneMesh& Mesh, float Shade,
		std::size_t FirstCorner, std::size_t FirstPolygon, FFieldSceneDraw& Draw)
	{
		const FFloat3 Up = Draw.FloorUp;
		if (Up.IsZero() || Draw.Sun.IsZero())
		{
			return;
		}
		const auto Cross = [](const FFloat3& A, const FFloat3& B) { return FFloat3(A.Y * B.Z - A.Z * B.Y, A.Z * B.X - A.X * B.Z, A.X * B.Y - A.Y * B.X); };
		const auto Dot = [](const FFloat3& A, const FFloat3& B) { return A.X * B.X + A.Y * B.Y + A.Z * B.Z; };
		// An order's entry may carry SolidCorner beside its corner's number.
		const auto CornerAt = [&Mesh, &Draw](uint32 Index) -> const FFieldSceneCorner&
		{ Index &= ~FFieldSceneDraw::SolidCorner; return Index < Mesh.Corners() ? Mesh.CornerList()[Index] : Draw.DynamicCorners[Index - Mesh.Corners()]; };
		const auto ViewOf = [&Draw](const FFieldSceneCorner& Corner)
		{
			const FFloat4* Rows = &Draw.Objects[3 * static_cast<std::size_t>(Corner.Object)];
			const FFloat3& At = Corner.Position;
			return FFloat3(Rows[0].X * At.X + Rows[0].Y * At.Y + Rows[0].Z * At.Z + Rows[0].W,
				Rows[1].X * At.X + Rows[1].Y * At.Y + Rows[1].Z * At.Z + Rows[1].W,
				Rows[2].X * At.X + Rows[2].Y * At.Y + Rows[2].Z * At.Z + Rows[2].W);
		};
		constexpr std::size_t QuadCornerCount = std::size(QuadTriangleCorners);
		const auto Stands = [&Latest](std::size_t Quad)
		{
			// What lies flat already, and what water hides the feet of, casts none.
			const FFieldCharacterView& Character = Latest.Characters[Latest.Quads[Quad].Character];
			return !Character.bOnFloor && Character.Clip == ESpriteClip::None;
		};
		// The followed character's height, which the others' shade is sampled by.
		float Height = 0.0f;
		float Nearest = std::numeric_limits<float>::max();
		for (std::size_t Quad = 0; Quad < Latest.Quads.size(); ++Quad)
		{
			if (!Stands(Quad))
			{
				continue;
			}
			for (std::size_t Corner = 0; Corner < QuadCornerCount; ++Corner)
			{
				const FFieldSceneCorner& At = Draw.DynamicCorners[FirstCorner + Quad * QuadCornerCount + Corner];
				const std::size_t Row = 3 * static_cast<std::size_t>(At.Object);
				const FFloat3 Origin(Draw.Objects[Row].W, Draw.Objects[Row + 1].W, Draw.Objects[Row + 2].W);
				const float Off = std::fabs(Origin.Z - Draw.SunFocus);
				if (Off < Nearest)
				{
					Nearest = Off;
					Height = 0.0f;
				}
				if (Off == Nearest)
				{
					Height = std::max(Height, -At.Position.Y);
				}
			}
		}
		const auto AddRun = [&Draw](uint32 First, EFieldPass Pass)
		{
			const uint32 Count = static_cast<uint32>(Draw.ShadowOrder.size()) - First;
			if (Count > 0)
			{
				Draw.ShadowRuns.push_back({First, Count, static_cast<uint8>(Pass)});
			}
		};
		// The map's models whole, from the mesh: what the camera sees of them is all the drawing order holds, and a
		// wall turned away from it casts as well. See-through, hidden and painted backgrounds cast nothing.
		const uint32 Scenery = static_cast<uint32>(Scene.Polygons.size());
		for (uint32 Polygon = 0; Polygon < Scenery; ++Polygon)
		{
			const FFieldScenePolygon& Source = Scene.Polygons[Polygon];
			const FFieldSceneObject& Object = Scene.Objects[Source.Object];
			if (Object.bHidden || Object.bBackground || Object.bPicture || Scene.PrimitiveOf(Source).IsSemiTransparent())
			{
				continue;
			}
			// A model whose vertices or texels changed is drawn from corners of its own.
			const bool bRedirected = Polygon < Draw.Redirects.size() && Draw.Redirects[Polygon] != FFieldSceneDraw::NoRedirect;
			const uint32 FirstOf = bRedirected ? Mesh.Corners() + Draw.Redirects[Polygon] : Mesh.FirstCorner(Polygon);
			const uint32 First = static_cast<uint32>(Draw.ShadowOrder.size());
			for (uint32 At = FirstOf; At + 2 < FirstOf + Mesh.CornerCount(Polygon); At += 3)
			{
				Draw.ShadowOrder.insert(Draw.ShadowOrder.end(), {At, At + 1, At + 2});
			}
			// One run holds the scenery's polygons on end.
			if (!Draw.ShadowRuns.empty() && Draw.ShadowRuns.back().FirstVertex + Draw.ShadowRuns.back().VertexCount == First)
			{
				Draw.ShadowRuns.back().VertexCount += static_cast<uint32>(Draw.ShadowOrder.size()) - First;
			}
			else
			{
				AddRun(First, EFieldPass::Opaque);
			}
		}
		// The gears and the children's models, run by run as they are drawn.
		for (const FFieldDrawRun& Run : Draw.Runs)
		{
			if (Run.Depth == EFieldRunDepth::None || Run.Depth == EFieldRunDepth::OutsideMask || Run.Depth == EFieldRunDepth::PushedBack
				|| Run.Pass == static_cast<uint8>(EFieldPass::SemiTransparentTexels) || Run.Pass == static_cast<uint8>(EFieldPass::BlendAll))
			{
				continue;
			}
			const uint32 First = static_cast<uint32>(Draw.ShadowOrder.size());
			for (uint32 At = Run.FirstVertex; At + 2 < Run.FirstVertex + Run.VertexCount; At += 3)
			{
				const uint32 Polygon = CornerAt(Draw.Order[At]).Polygon;
				if (Polygon < Scenery)
				{
					continue;
				}
				const FFieldScenePolygonState& State = Polygon < Mesh.Polygons() ? Mesh.States()[Polygon] : Draw.DynamicPolygons[Polygon - Mesh.Polygons()];
				// Characters are shadowed below; effects cast nothing.
				if ((State.Flags & FieldPolygonFlags::Sprite) == 0)
				{
					Draw.ShadowOrder.insert(Draw.ShadowOrder.end(), {Draw.Order[At], Draw.Order[At + 1], Draw.Order[At + 2]});
				}
			}
			AddRun(First, static_cast<EFieldPass>(Run.Pass));
		}

		// How much of each standing character the casters hide from the sun. Worked out here for the sprite as a whole,
		// it is the same whatever the camera does, and no pixel of it comes and goes.
		const FFloat3 Across = Cross(Up, Draw.Sun).Normalized();
		const FFloat3 Aloft = Cross(Draw.Sun, Across);
		const auto Seen = [&](const FFloat3& Point) { return FFloat3(Dot(Point, Across), Dot(Point, Aloft), Dot(Point, Draw.Sun)); };
		std::vector<FFloat3> Casters;
		Casters.reserve(Draw.ShadowOrder.size());
		for (const uint32 Index : Draw.ShadowOrder)
		{
			Casters.push_back(Seen(ViewOf(CornerAt(Index))));
		}
		// The casters about a character, the only ones its samples need trying against.
		std::vector<FFloat3> Near;
		const auto Gather = [&Casters, &Near](const FFloat3& Middle, float Reach)
		{
			Near.clear();
			for (std::size_t At = 0; At + 2 < Casters.size(); At += 3)
			{
				const FFloat3& A = Casters[At];
				const FFloat3& B = Casters[At + 1];
				const FFloat3& C = Casters[At + 2];
				if (std::max({A.X, B.X, C.X}) >= Middle.X - Reach && std::min({A.X, B.X, C.X}) <= Middle.X + Reach
					&& std::max({A.Y, B.Y, C.Y}) >= Middle.Y - Reach && std::min({A.Y, B.Y, C.Y}) <= Middle.Y + Reach
					&& std::max({A.Z, B.Z, C.Z}) >= Middle.Z - Reach)
				{
					Near.insert(Near.end(), {A, B, C});
				}
			}
		};
		const auto Hidden = [&Near](const FFloat3& Point, float Beyond)
		{
			for (std::size_t At = 0; At + 2 < Near.size(); At += 3)
			{
				const FFloat3& A = Near[At];
				const FFloat3& B = Near[At + 1];
				const FFloat3& C = Near[At + 2];
				if (std::max({A.X, B.X, C.X}) < Point.X || std::min({A.X, B.X, C.X}) > Point.X
					|| std::max({A.Y, B.Y, C.Y}) < Point.Y || std::min({A.Y, B.Y, C.Y}) > Point.Y)
				{
					continue;
				}
				const float Area = (B.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (B.Y - A.Y);
				if (std::fabs(Area) < 1e-3f)
				{
					continue;
				}
				const float U = ((Point.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (Point.Y - A.Y)) / Area;
				const float V = ((B.X - A.X) * (Point.Y - A.Y) - (Point.X - A.X) * (B.Y - A.Y)) / Area;
				// Towards the sun from the point, and past what it stands against.
				if (U >= 0.0f && V >= 0.0f && U + V <= 1.0f && A.Z + U * (B.Z - A.Z) + V * (C.Z - A.Z) > Point.Z + Beyond)
				{
					return true;
				}
			}
			return false;
		};
		std::vector<float> Shaded(Latest.Characters.size(), -1.0f);
		for (std::size_t Quad = 0; Quad < Latest.Quads.size() && Height > 0.0f; ++Quad)
		{
			const std::size_t Character = Latest.Quads[Quad].Character;
			if (Latest.Characters[Character].bOnFloor)
			{
				continue;
			}
			if (Shaded[Character] < 0.0f)
			{
				const std::size_t Row = 3 * static_cast<std::size_t>(Draw.DynamicCorners[FirstCorner + Quad * QuadCornerCount].Object);
				const FFloat3 Origin(Draw.Objects[Row].W, Draw.Objects[Row + 1].W, Draw.Objects[Row + 2].W);
				Gather(Seen(Origin + Up * (0.5f * Height)), Height);
				// Many points over the sprite, so that its shade changes by little at a time as it crosses an edge.
				int32 Count = 0;
				for (int32 High = 0; High < 8; ++High)
				{
					for (int32 Wide = -2; Wide <= 2; ++Wide)
					{
						const FFloat3 Point = Origin + Up * ((0.15f + 0.1f * static_cast<float>(High)) * Height)
							+ Across * (0.1f * static_cast<float>(Wide) * Height);
						Count += Hidden(Seen(Point), 0.1f * Height) ? 1 : 0;
					}
				}
				Shaded[Character] = static_cast<float>(Count) / 40.0f;
			}
			const float Dark = Shaded[Character];
			if (Dark <= 0.0f)
			{
				continue;
			}
			FFieldScenePolygonState& State = Draw.DynamicPolygons[FirstPolygon + Quad];
			FSceneColors& Colors = Draw.Colors[Mesh.Polygons() + FirstPolygon + Quad];
			// A raw sprite draws its texels alone: it takes the neutral colour, then shaded.
			const bool bRaw = (State.Flags & FieldPolygonFlags::Raw) != 0;
			State.Flags &= ~FieldPolygonFlags::Raw;
			// As the ground's shading does: the sun gone, and what is left cooler.
			const float Darken[3] = {1.0f - Dark * (1.0f - 0.82f * (1.0f - 0.5f * Shade)), 1.0f - Dark * (1.0f - 0.85f * (1.0f - 0.46f * Shade)),
				1.0f - Dark * (1.0f - 0.91f * (1.0f - 0.3f * Shade))};
			const auto Darkened = [&Darken, bRaw](uint32 Color)
			{
				uint32 Out = Color & 0xFF000000;
				for (int32 Channel = 0; Channel < 3; ++Channel)
				{
					const uint32 Value = bRaw ? 0x80u : (Color >> (8 * Channel)) & 0xFF;
					Out |= static_cast<uint32>(static_cast<float>(Value) * std::max(Darken[Channel], 0.0f)) << (8 * Channel);
				}
				return Out;
			};
			Colors = FSceneColors(Darkened(Colors.Corners[0]), Darkened(Colors.Corners[1]), Darkened(Colors.Corners[2]),
				Darkened(Colors.Corners[3]));
		}

		// The characters' shadows: the sprite's width across the sun's way, each point of its height carried down its ray.
		const float Rise = Dot(Up, Draw.Sun);
		if (Rise < 0.2f)
		{
			return;
		}
		// Fixed to the world, not turned to the camera's side of it: the shadows would mirror at once as the camera passed.
		const FFloat3 Side = Cross(Up, Draw.Sun).Normalized();
		std::vector<uint32> Standing;
		for (std::size_t Quad = 0; Quad < Latest.Quads.size(); ++Quad)
		{
			if (!Stands(Quad))
			{
				continue;
			}
			const uint32 Polygon = Mesh.Polygons() + static_cast<uint32>(Draw.DynamicPolygons.size());
			for (std::size_t Corner = 0; Corner < QuadCornerCount; ++Corner)
			{
				// A standing character's corners are counted from its feet, by a matrix of its own that only moves them.
				FFieldSceneCorner Out = Draw.DynamicCorners[FirstCorner + Quad * QuadCornerCount + Corner];
				const float High = -Out.Position.Y;
				Out.Position = Side * Out.Position.X + (Up - Draw.Sun * (1.0f / Rise)) * High;
				Out.Polygon = Polygon;
				Draw.GroundOrder.push_back(Mesh.Corners() + static_cast<uint32>(Draw.DynamicCorners.size()));
				Draw.DynamicCorners.push_back(Out);
			}
			FFieldScenePolygonState State = Draw.DynamicPolygons[FirstPolygon + Quad];
			State.Flags = FieldPolygonFlags::Sprite;
			Draw.DynamicPolygons.push_back(State);
			// Black: its texels only give its shape.
			Draw.Colors.emplace_back(0u, 0u, 0u, 0u);
			// And for the shadow map, the sprite standing upright across the sun's way, whatever way the camera looks.
			for (std::size_t Corner = 0; Corner < QuadCornerCount; ++Corner)
			{
				FFieldSceneCorner Out = Draw.DynamicCorners[FirstCorner + Quad * QuadCornerCount + Corner];
				Out.Position = Side * Out.Position.X + Up * -Out.Position.Y;
				Out.Polygon = Polygon;
				Standing.push_back(Mesh.Corners() + static_cast<uint32>(Draw.DynamicCorners.size()));
				Draw.DynamicCorners.push_back(Out);
			}
		}
		// Appended after the characters' shade was worked out: they shade no sprite.
		const uint32 First = static_cast<uint32>(Draw.ShadowOrder.size());
		Draw.ShadowOrder.insert(Draw.ShadowOrder.end(), Standing.begin(), Standing.end());
		AddRun(First, EFieldPass::Opaque);
	}

	void AddFieldBackdrop(const FFieldFrame& Latest, const FFieldFrame* Previous, const FViewBlend& Views, const FFieldSceneMesh& Mesh,
		FFieldSceneDraw& Draw)
	{
		Draw.BackdropCorners = static_cast<uint32>(Draw.DynamicCorners.size());
		Draw.BackdropCornerCount = 0;
		Draw.BackdropRegions.clear();
		if (!Latest.Backdrop.bShown)
		{
			Draw.BackdropQuads.clear();
			return;
		}
		Draw.BackdropRegions = PanoramaTextureRegions(Latest.Backdrop.Panorama);
		const FFieldBackdrop Backdrop = Previous != nullptr ? BlendFieldBackdrop(Previous->Backdrop, Latest.Backdrop, Views.Alpha) : Latest.Backdrop;
		DrawFieldBackdrop(Backdrop, -BackdropBeyond, FieldBackdropWidth + BackdropBeyond, Draw.BackdropQuads);
		const uint32 Identity = Mesh.ViewSpaceObject();
		// Its packets are scrolled to the view between the ticks already, which everything in view space is yet to be moved to.
		FAffine Back = FAffine::Identity();
		Views.Between.Invert(Back);
		// Far behind anything the field draws, placed where it projects onto the screen's pixels.
		const float Scale = BackdropDepth / std::max(Draw.ProjectionDistance, 1.0f);
		for (const FFieldBackdropQuad& Quad : Draw.BackdropQuads)
		{
			const bool bTextured = Quad.Kind == FFieldBackdropQuad::EKind::Textured;
			const uint32 Polygon = Mesh.Polygons() + static_cast<uint32>(Draw.DynamicPolygons.size());
			for (const int32 Corner : QuadTriangleCorners)
			{
				const std::array<int16, 2>& At = Quad.Corners[static_cast<std::size_t>(Corner)];
				FFieldSceneCorner& Out = Draw.DynamicCorners.emplace_back();
				Out.Position = FFloat3(Back.Place({static_cast<float>(At[0] - FieldScreenCenterX) * Scale,
					static_cast<float>(At[1] - FieldScreenCenterY) * Scale, BackdropDepth}));
				const std::array<uint8, 2>& Texel = Quad.Texels[static_cast<std::size_t>(Corner)];
				Out.TexCoord = FFloat2(Texel[0], Texel[1]);
				Out.Polygon = Polygon;
				Out.Object = Identity;
				Out.Corner = Quad.Kind == FFieldBackdropQuad::EKind::Graded ? static_cast<uint32>(Corner) : 0;
			}
			Draw.BackdropCornerCount += QuadCorners;
			FFieldScenePolygonState& State = Draw.DynamicPolygons.emplace_back();
			State.Texture = NoTextureView;
			if (bTextured)
			{
				State.Texture = PackTextureView(FTexturePage::FromAttribute(Quad.TexturePage), FClutPosition::FromAttribute(Quad.Clut));
				State.Flags = FieldPolygonFlags::Raw;
				// The packet's texels run to the far column and row themselves.
				State.TexelMin = PackClampedTexel(std::min(Quad.Texels[0][0], Quad.Texels[1][0]), std::min(Quad.Texels[0][1], Quad.Texels[2][1]));
				State.TexelMax = PackClampedTexel(std::max(Quad.Texels[0][0], Quad.Texels[1][0]), std::max(Quad.Texels[0][1], Quad.Texels[2][1]));
			}
			const auto Color = [&Quad](std::size_t Corner) { return PackRgb(Quad.Colors[Corner][0], Quad.Colors[Corner][1], Quad.Colors[Corner][2]); };
			Draw.Colors.emplace_back(Color(0), Color(1), Color(2), Color(3));
		}
	}

	void AddFieldParticleQuads(const FFieldFrame& Latest, const FFieldFrame* Previous, const FViewBlend& Views, const FFieldSceneMesh& Mesh,
		FFieldSceneDraw& Draw)
	{
		const uint32 Identity = Mesh.ViewSpaceObject();
		const auto MiddleOf = [](const FFieldParticleQuad& Quad)
		{ return (FFloat3(Quad.ViewCorner(0)) + FFloat3(Quad.ViewCorner(1)) + FFloat3(Quad.ViewCorner(2)) + FFloat3(Quad.ViewCorner(3))) / 4.0f; };
		Draw.ParticleCorners = static_cast<uint32>(Draw.DynamicCorners.size());
		for (const FFieldParticleQuad& Particle : Latest.Particles)
		{
			const FFieldParticleQuad* Before = ParticleBefore(Particle, Previous);
			const uint32 Polygon = Mesh.Polygons() + static_cast<uint32>(Draw.DynamicPolygons.size());
			int32 LowU = 255, LowV = 255, HighU = 0, HighV = 0;
			// It faces the screen in either tick: only its middle is carried from the one view to the other.
			FFloat3 Carried;
			if (Before != nullptr)
			{
				const FFloat3 Middle = MiddleOf(*Before);
				Carried = FFloat3(Views.Carry.Place(Middle.ToArray())) - Middle;
			}
			for (const int32 Corner : QuadTriangleCorners)
			{
				const std::size_t At = static_cast<std::size_t>(Corner);
				const FFloat3 Now(Particle.ViewCorner(At));
				FFieldSceneCorner& Out = Draw.DynamicCorners.emplace_back();
				Out.Position = Before != nullptr ? Lerp(FFloat3(Before->ViewCorner(At)) + Carried, Now, Views.Alpha) : Now;
				Out.TexCoord = FFloat2(Particle.Texels[At][0], Particle.Texels[At][1]);
				Out.Polygon = Polygon;
				Out.Object = Identity;
				Out.Corner = 0;
			}
			for (const std::array<int16, 2>& Texel : Particle.Texels)
			{
				LowU = std::min<int32>(LowU, Texel[0]);
				LowV = std::min<int32>(LowV, Texel[1]);
				HighU = std::max<int32>(HighU, Texel[0]);
				HighV = std::max<int32>(HighV, Texel[1]);
			}
			FFieldScenePolygonState& State = Draw.DynamicPolygons.emplace_back();
			State.Texture = PackTextureView(FTexturePage::FromAttribute(Particle.TexturePage), FClutPosition::FromAttribute(Particle.Clut));
			State.Flags = FieldPolygonFlags::Sprite | FieldPolygonFlags::AtEntry(Particle.OtIndex);
			State.TexelMin = PackClampedTexel(LowU, LowV);
			State.TexelMax = PackClampedTexel(HighU - 1, HighV - 1);
			std::array<uint8, 3> Color = Particle.Color;
			if (Before != nullptr)
			{
				for (std::size_t Channel = 0; Channel < 3; ++Channel)
				{
					Color[Channel] = static_cast<uint8>(RoundToInt(Lerp(static_cast<float>(Before->Color[Channel]), static_cast<float>(Color[Channel]), Views.Alpha)));
				}
			}
			const uint32 Packed = PackRgb(Color[0], Color[1], Color[2]);
			Draw.Colors.emplace_back(Packed, Packed, Packed, Packed);
		}
	}

	void AddFieldChangedModels(const FFieldScene& Scene, const FFieldFrame& Latest, const FFieldFrame* Previous, float Alpha,
		const FFieldSceneMesh& Mesh, FFieldSceneDraw& Draw)
	{
		if (Latest.MovedModels.empty() && Latest.ScrolledModels.empty())
		{
			return;
		}
		if (Draw.Redirects.size() != Mesh.Polygons())
		{
			Draw.Redirects.assign(Mesh.Polygons(), FFieldSceneDraw::NoRedirect);
		}
		std::vector<FFloat3> Vertices;
		for (uint32 Object = 0; Object < Scene.Objects.size(); ++Object)
		{
			const auto Moved = std::find_if(Latest.MovedModels.begin(), Latest.MovedModels.end(), [Object](const FFieldMovedModel& Candidate) { return Candidate.Object == Object; });
			const auto Scrolled = std::find_if(Latest.ScrolledModels.begin(), Latest.ScrolledModels.end(), [Object](const FFieldScrolledModel& Candidate) { return Candidate.Object == Object; });
			if (Moved == Latest.MovedModels.end() && Scrolled == Latest.ScrolledModels.end())
			{
				continue;
			}
			const FFieldSceneObject& Placed = Scene.Objects[Object];
			const std::vector<FGteVector>& Rest = Scene.PartOf(Placed).Vertices;
			Vertices.clear();
			for (const FGteVector& Vertex : Rest)
			{
				Vertices.push_back(ToVector(Vertex));
			}
			if (Moved != Latest.MovedModels.end() && Moved->Count == Rest.size())
			{
				const FFieldMovedModel* Before = nullptr;
				if (Previous != nullptr)
				{
					const auto Found = std::find_if(Previous->MovedModels.begin(), Previous->MovedModels.end(), [Object](const FFieldMovedModel& Candidate) { return Candidate.Object == Object; });
					Before = Found != Previous->MovedModels.end() && Found->Count == Moved->Count ? &*Found : nullptr;
				}
				for (uint32 Vertex = 0; Vertex < Moved->Count; ++Vertex)
				{
					FFloat3 Drawn = ToVector(Latest.Vertices[Moved->First + Vertex]);
					if (Before != nullptr)
					{
						Drawn = Lerp(ToVector(Previous->Vertices[Before->First + Vertex]), Drawn, Alpha);
					}
					Vertices[Vertex] = Drawn;
				}
			}
			const uint8 ScrollU = Scrolled != Latest.ScrolledModels.end() ? Scrolled->U : 0;
			const uint8 ScrollV = Scrolled != Latest.ScrolledModels.end() ? Scrolled->V : 0;
			// Moved vertices are the model's own wherever they are; scrolled texels leave its joins as they hold.
			const FJoinsHeld Held = JoinsHeld(Latest, Previous);
			const bool bMoved = Moved != Latest.MovedModels.end();
			for (uint32 Index = Placed.FirstPolygon; Index < Placed.FirstPolygon + Placed.PolygonCount; ++Index)
			{
				AddChangedPolygon(Scene, Index, [&Vertices](uint16 Number) { return Vertices[Number]; }, ScrollU, ScrollV, bMoved ? nullptr : &Held, Mesh, Draw);
			}
		}
	}

	void AddFieldReleasedJoins(const FFieldScene& Scene, const FFieldFrame& Latest, const FFieldFrame* Previous, const FFieldSceneMesh& Mesh,
		FFieldSceneDraw& Draw)
	{
		const std::span<const uint32> Joined = Mesh.JoinedPolygons();
		if (Joined.empty() || Latest.Scenery.Objects.size() != Scene.Objects.size())
		{
			return;
		}
		const FJoinsHeld Held = JoinsHeld(Latest, Previous);
		bool bAllStand = true;
		for (uint32 Object = 0; Object < Scene.Objects.size() && bAllStand; ++Object)
		{
			bAllStand = Held.Stands(Object);
		}
		if (bAllStand)
		{
			return;
		}
		if (Draw.Redirects.size() != Mesh.Polygons())
		{
			Draw.Redirects.assign(Mesh.Polygons(), FFieldSceneDraw::NoRedirect);
		}
		for (const uint32 Index : Joined)
		{
			if (Draw.Redirects[Index] != FFieldSceneDraw::NoRedirect)
			{
				continue;
			}
			const FFieldScenePolygon& Polygon = Scene.Polygons[Index];
			const FMdlPrimitive& Primitive = Scene.PrimitiveOf(Polygon);
			bool bHolds = true;
			for (int32 Corner = 0; Corner < Primitive.Traits().Corners && bHolds; ++Corner)
			{
				const FFieldSceneJoin* Join = Scene.JoinOf(Polygon.Object, Primitive.Vertices[static_cast<std::size_t>(Corner)]);
				bHolds = Join == nullptr || Held.Holds(*Join);
			}
			if (bHolds)
			{
				continue;
			}
			const std::vector<FGteVector>& Own = Scene.PartOf(Scene.Objects[Polygon.Object]).Vertices;
			AddChangedPolygon(Scene, Index, [&Own](uint16 Number) { return ToVector(Own[Number]); }, 0, 0, &Held, Mesh, Draw);
		}
	}
}
