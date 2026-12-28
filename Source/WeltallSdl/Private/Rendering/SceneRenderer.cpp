#include "Rendering/SceneRenderer.h"

#include "FieldSceneMainDepthPS.h"
#include "FieldSceneMainFilteredPS.h"
#include "FieldSceneMainFilteredReplacedPS.h"
#include "FieldSceneMainMultisampledFilteredPS.h"
#include "FieldSceneMainMultisampledFilteredReplacedPS.h"
#include "FieldSceneMainMultisampledPS.h"
#include "FieldSceneMainMultisampledReplacedPS.h"
#include "FieldSceneMainMultisampledUpscaledPS.h"
#include "FieldSceneMainMultisampledUpscaledReplacedPS.h"
#include "FieldSceneMainPS.h"
#include "FieldSceneMainReplacedPS.h"
#include "FieldSceneMainUpscaledPS.h"
#include "FieldSceneMainUpscaledReplacedPS.h"
#include "FieldSceneMainVS.h"
#include "Rendering/BlendState.h"
#include "Kit/Gpu/Gpu.h"
#include "Kit/Gpu/GpuBuffers.h"
#include "Kit/Gpu/GpuCommon.h"
#include "Kit/Gpu/KeptTexture.h"
#include "Kit/Gpu/RenderPass.h"
#include "Rendering/DisplayRects.h"
#include "Rendering/PicturePasses.h"
#include "Rendering/PictureRenderer.h"
#include "Rendering/SceneMesh.h"
#include "Rendering/VramTexture.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_log.h>

#include <algorithm>
#include <iterator>
#include <optional>

namespace Weltall::Sdl
{
	namespace
	{
		constexpr uint32 VertexBuffers = 7;
		/** The textures the pixel shader has of its own, before the replacements'. */
		constexpr uint32 OwnTextures = 3;
		constexpr uint32 PixelTextures = OwnTextures + static_cast<uint32>(FReplacementTextures::Count);

		/** FieldScene.hlsl's vertex shader's uniforms. */
		struct FVertexParameters
		{
			/** What gives a point of the view drawn the depth it had in the tick's own (FFieldSceneDraw::TickDepth). */
			FFloat4 TickDepth;
			/** The world's up in view space, zero where the shadows are drawn as the painter's order alone. */
			FFloat3 FloorUp;
			float NearPlane = ScenePasses::NearPlane;
			/** SceneProjectionScale's. */
			FFloat2 ProjectionScale;
			/** The rest as FSceneRunDraw has it. */
			FFloat2 ShadowHeights;
			/** The mesh's corners and polygons, after which the frame's own are counted. */
			uint32 StaticCorners = 0;
			uint32 StaticPolygons = 0;
			uint32 FirstVertex = 0;
			float EntryMargin = 0.0f;
			uint32 SlopeMargin = 0;
			FReplacementParameters Replacements;
		};
		static_assert(sizeof(FVertexParameters) == 80);

		/** Its pixel shader's. */
		struct FPixelParameters
		{
			uint32 DrawPass = 0;
			uint32 Filter = 0;
			uint32 SpriteFilter = 0;
			float ColorScale = 1.0f;
			float OutputAlpha = 1.0f;
			FReplacementParameters Replacements;
		};
		static_assert(sizeof(FPixelParameters) == 32);

#define WELTALL_SCENE_SHADER(Entry) SdlKit::FShaderCode{FieldScene##Entry##Spirv, FieldScene##Entry##Msl, #Entry}
		/** The versions of the pixel shader, as FSceneRenderer::PixelShaders has them. */
		constexpr SdlKit::FShaderCode PixelShaderCodes[2 * FScenePixelShader::Count] = {
			WELTALL_SCENE_SHADER(MainPS), WELTALL_SCENE_SHADER(MainReplacedPS),
			WELTALL_SCENE_SHADER(MainFilteredPS), WELTALL_SCENE_SHADER(MainFilteredReplacedPS),
			WELTALL_SCENE_SHADER(MainUpscaledPS), WELTALL_SCENE_SHADER(MainUpscaledReplacedPS),
			WELTALL_SCENE_SHADER(MainMultisampledPS), WELTALL_SCENE_SHADER(MainMultisampledReplacedPS),
			WELTALL_SCENE_SHADER(MainMultisampledFilteredPS), WELTALL_SCENE_SHADER(MainMultisampledFilteredReplacedPS),
			WELTALL_SCENE_SHADER(MainMultisampledUpscaledPS), WELTALL_SCENE_SHADER(MainMultisampledUpscaledReplacedPS),
		};

		EBlendState BlendOf(ESceneBlend Blend)
		{
			switch (Blend)
			{
			case ESceneBlend::None:
				return EBlendState::None;
			case ESceneBlend::Average:
				return EBlendState::Average;
			case ESceneBlend::Add:
				return EBlendState::Add;
			case ESceneBlend::Subtract:
				return EBlendState::Subtract;
			case ESceneBlend::Opaque:
				break;
			}
			return EBlendState::Replace;
		}

		SDL_GPUCompareOp CompareOf(ESceneCompare Compare)
		{
			switch (Compare)
			{
			case ESceneCompare::GreaterEqual:
				return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
			case ESceneCompare::Equal:
				return SDL_GPU_COMPAREOP_EQUAL;
			case ESceneCompare::NotEqual:
				return SDL_GPU_COMPAREOP_NOT_EQUAL;
			case ESceneCompare::Always:
				break;
			}
			return SDL_GPU_COMPAREOP_ALWAYS;
		}

		SDL_GPUDepthStencilState DepthStateOf(const FSceneDepthState& Depth)
		{
			SDL_GPUDepthStencilState State{};
			State.compare_op = CompareOf(Depth.Depth);
			// Depth is written only by a draw that is tested.
			State.enable_depth_test = Depth.Depth != ESceneCompare::Always || Depth.bDepthWrite;
			State.enable_depth_write = Depth.bDepthWrite;
			State.enable_stencil_test = Depth.bStencil;
			SDL_GPUStencilOpState Stencil{};
			Stencil.fail_op = SDL_GPU_STENCILOP_KEEP;
			Stencil.depth_fail_op = SDL_GPU_STENCILOP_KEEP;
			Stencil.pass_op = Depth.Drawn == ESceneStencil::Replace ? SDL_GPU_STENCILOP_REPLACE
				: Depth.Drawn == ESceneStencil::Zero ? SDL_GPU_STENCILOP_ZERO : SDL_GPU_STENCILOP_KEEP;
			Stencil.compare_op = CompareOf(Depth.Stencil);
			State.front_stencil_state = Stencil;
			State.back_stencil_state = Stencil;
			State.compare_mask = Depth.StencilReads;
			State.write_mask = Depth.StencilWrites;
			return State;
		}

		SDL_GPUTextureFormat DepthFormatOf(SDL_GPUDevice* Device)
		{
			return SDL_GPUTextureSupportsFormat(Device, SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)
				? SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT : SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
		}

		SdlKit::FShaderBindings Bindings(uint32 Samplers, uint32 StorageBuffers)
		{
			SdlKit::FShaderBindings Made;
			Made.Samplers = Samplers;
			Made.StorageBuffers = StorageBuffers;
			Made.UniformBuffers = 1;
			return Made;
		}
	}

	struct FSceneRenderer::FReadyScene
	{
		std::shared_ptr<const IDisplaySceneMesh> Mesh;
		std::shared_ptr<IDisplayVram> Vram;
		std::shared_ptr<const FFieldSceneDraw> Draw;
		/** Drawn over its target (FDisplayScene::bOver). */
		bool bOver = false;
		/** Whether its buffers and pictures are there. */
		bool bReady = false;
		/** The pixels of the target it takes, and its picture's, Factor for each of them each way. */
		FDisplayRect Area;
		int32 Factor = 1;
		int32 Width = 0;
		int32 Height = 0;
		bool bMultisampled = false;
		/** What the scene drew before its screen wave, drawn again through the wave's grid. */
		std::optional<FPictureRenderer::FPrepared> Wave;

		SdlKit::FStreamBuffer DynamicCorners{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		SdlKit::FStreamBuffer DynamicPolygons{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		SdlKit::FStreamBuffer Order{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		SdlKit::FStreamBuffer Objects{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		SdlKit::FStreamBuffer Colors{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};

		/** The samples the scene is drawn in, its depth, the picture they come to, and the picture before its wave. */
		SdlKit::FKeptTexture Samples;
		SdlKit::FKeptTexture Depth;
		SdlKit::FKeptTexture Picture;
		SdlKit::FKeptTexture BeforeWave;
		/** Depth's, where the scene is sorted by it. */
		SDL_GPUTexture* DepthTarget = nullptr;
		/** Whether DepthTarget is kept after the scene is drawn, for the HD-2D look to read. */
		bool bDepthRead = false;
		/** The HD-2D light spill of the picture, an eighth its size on screen; null when there is none. */
		SDL_GPUTexture* GlowTarget = nullptr;
		SdlKit::FKeptTexture Glow;
		/** The HD-2D ambient occlusion of the scene, a third its size on screen each way; null when there is none. */
		SDL_GPUTexture* OcclusionTarget = nullptr;
		SdlKit::FKeptTexture Occlusion;
		/** The depth of what occludes, alone. */
		SDL_GPUTexture* OccluderTarget = nullptr;
		SdlKit::FKeptTexture Occluders;
		SdlKit::FStreamBuffer OccluderOrder{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		std::vector<FFieldDrawRun> OccluderRuns;
		/** The depth of the scene as the sun sees it, what that was drawn with, and how HD-2D reads it. */
		SDL_GPUTexture* ShadowTarget = nullptr;
		SdlKit::FKeptTexture Shadow;
		SdlKit::FStreamBuffer ShadowObjects{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		SdlKit::FStreamBuffer ShadowPolygons{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		SdlKit::FStreamBuffer ShadowOrder{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		/** The characters alone as the camera sees them, at their true depths, for HD-2D to know their pixels by. */
		SDL_GPUTexture* SpriteTarget = nullptr;
		SdlKit::FKeptTexture Sprites;
		SdlKit::FStreamBuffer SpriteOrder{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		std::vector<FFieldDrawRun> SpriteRuns;
		SDL_GPUTexture* GroundTarget = nullptr;
		SdlKit::FKeptTexture Ground;
		SdlKit::FStreamBuffer GroundOrder{SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ};
		std::vector<FFieldDrawRun> GroundRuns;
		FHd2dView View;
	};

	SDL_GPUSampleCount FSceneRenderer::MultisampledCount(SDL_GPUDevice* Device, SDL_GPUTextureFormat TargetFormat)
	{
		static_assert(ScenePasses::MsaaSamples == 4);
#if defined(SDL_PLATFORM_ANDROID)
		const std::string_view AndroidAdapter = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(Device), SDL_PROP_GPU_DEVICE_NAME_STRING, "");
#else
		const std::string_view AndroidAdapter;
#endif
		return SceneSamples(EFieldAntiAliasing::Msaa, AndroidAdapter) > 1 && SDL_GPUTextureSupportsSampleCount(Device, TargetFormat, SDL_GPU_SAMPLECOUNT_4)
			&& SDL_GPUTextureSupportsSampleCount(Device, DepthFormatOf(Device), SDL_GPU_SAMPLECOUNT_4) ? SDL_GPU_SAMPLECOUNT_4 : SDL_GPU_SAMPLECOUNT_1;
	}

	std::unique_ptr<FSceneRenderer> FSceneRenderer::Create(SDL_GPUDevice* Device, SDL_GPUTextureFormat TargetFormat, const SdlKit::FGpuCommon& Common,
		FPictureRenderer& Pictures, const FPicturePasses& Passes)
	{
		std::unique_ptr<FSceneRenderer> Renderer(new FSceneRenderer());
		Renderer->Device = Device;
		Renderer->Format = TargetFormat;
		Renderer->DepthFormat = DepthFormatOf(Device);
		Renderer->Multisampled = MultisampledCount(Device, TargetFormat);
		Renderer->Common = &Common;
		Renderer->Pictures = &Pictures;
		Renderer->Passes = &Passes;
		Renderer->VertexShader = SdlKit::FGpuShader(Device, SdlKit::CreateShader(Device, WELTALL_SCENE_SHADER(MainVS), SDL_GPU_SHADERSTAGE_VERTEX,
			Bindings(static_cast<uint32>(FReplacementTextures::Tables), VertexBuffers)));
		Renderer->DepthPixelShader = SdlKit::FGpuShader(Device, SdlKit::CreateShader(Device, WELTALL_SCENE_SHADER(MainDepthPS), SDL_GPU_SHADERSTAGE_FRAGMENT, {}));
		return Renderer->VertexShader && Renderer->DepthPixelShader && Renderer->PixelShaderFor({}, false) != nullptr && Renderer->PixelShaderFor({}, true) != nullptr
			? std::move(Renderer) : nullptr;
	}

	FSceneRenderer::~FSceneRenderer() = default;

	const FSceneRenderer::FReadyScene& FSceneRenderer::Prepare(SDL_GPUCopyPass* Copy, const FDisplayScene& Scene, const FDisplayRect& Area)
	{
		if (ReadyCount == ReadyScenes.size())
		{
			ReadyScenes.push_back(std::make_unique<FReadyScene>());
		}
		FReadyScene& Ready = *ReadyScenes[ReadyCount++];
		Ready.Mesh = Scene.Mesh;
		Ready.Vram = Scene.Vram;
		Ready.Draw = Scene.Draw;
		Ready.bOver = Scene.bOver;
		Ready.Area = Area;
		Ready.bReady = false;
		Ready.Wave.reset();
		Ready.DepthTarget = nullptr;
		Ready.bDepthRead = false;
		Ready.GlowTarget = nullptr;
		Ready.OcclusionTarget = nullptr;
		Ready.OccluderTarget = nullptr;
		Ready.ShadowTarget = nullptr;
		Ready.SpriteTarget = nullptr;
		Ready.GroundTarget = nullptr;
		Ready.View = {};
		const FFieldSceneDraw& Draw = *Scene.Draw;
		// Samples cannot be read back as one depth, so the HD-2D look takes the place of multisampling where it reads depth.
		Ready.bMultisampled = !Scene.bOver && !(bHd2d && Draw.bDepthBuffer) && Draw.AntiAliasing == EFieldAntiAliasing::Msaa && Multisampled != SDL_GPU_SAMPLECOUNT_1;
		Ready.Factor = !Scene.bOver && Draw.AntiAliasing == EFieldAntiAliasing::Supersampling ? ScenePasses::SupersamplingFactor : 1;
		Ready.Width = Area.Width * Ready.Factor;
		Ready.Height = Area.Height * Ready.Factor;
		if (Area.Width <= 0 || Area.Height <= 0 || static_cast<const FVramTexture&>(*Scene.Vram).Units() == nullptr)
		{
			return Ready;
		}

		const FSceneMesh& Mesh = static_cast<const FSceneMesh&>(*Scene.Mesh);
		Mesh.Upload(Device, Copy);
		std::vector<FFloat4> StretchedObjects;
		std::vector<FFieldSceneCorner> StretchedCorners;
		const bool bStretched = StretchFieldPictureScene(Draw, FieldPictureStretchFactor(Ready.Width, Ready.Height), StretchedObjects, StretchedCorners);
		Ready.bReady = Mesh.Corners() != nullptr && Mesh.Polygons() != nullptr
			&& Ready.DynamicCorners.SendList(Device, Copy, bStretched ? StretchedCorners : Draw.DynamicCorners)
			&& Ready.DynamicPolygons.SendList(Device, Copy, Draw.DynamicPolygons)
			&& Ready.Order.SendList(Device, Copy, Draw.Order)
			&& Ready.Objects.SendList(Device, Copy, bStretched ? StretchedObjects : Draw.Objects)
			&& Ready.Colors.SendList(Device, Copy, Draw.Colors);
		if (!Ready.bReady || Scene.bOver)
		{
			return Ready;
		}

		constexpr SDL_GPUTextureUsageFlags PictureUsage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
		const auto Fit = [&Ready, this](SdlKit::FKeptTexture& Target, SDL_GPUTextureFormat TargetFormat, SDL_GPUSampleCount Samples, SDL_GPUTextureUsageFlags Usage)
		{
			SDL_GPUTexture* Texture = Target.Fit(Device, TargetFormat, Ready.Width, Ready.Height, Samples, Usage);
			Ready.bReady &= Texture != nullptr;
			return Texture;
		};
		Fit(Ready.Picture, Format, SDL_GPU_SAMPLECOUNT_1, PictureUsage);
		if (Ready.bMultisampled)
		{
			Fit(Ready.Samples, Format, Multisampled, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
		}
		if (Draw.bDepthBuffer)
		{
			constexpr SDL_GPUTextureUsageFlags ReadUsage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
			const bool bReadable = !Ready.bMultisampled && SDL_GPUTextureSupportsFormat(Device, DepthFormat, SDL_GPU_TEXTURETYPE_2D, ReadUsage);
			Ready.DepthTarget = Fit(Ready.Depth, DepthFormat, Ready.bMultisampled ? Multisampled : SDL_GPU_SAMPLECOUNT_1,
				bReadable ? ReadUsage : SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
			// A wave's second pass clears the depth of what was drawn before it.
			Ready.bDepthRead = bHd2d && bReadable && !Draw.bWave && Ready.DepthTarget != nullptr;
		}
		if (bHd2d && Hd2dStrengths.Light > 0.0f)
		{
			Ready.GlowTarget = Ready.Glow.Fit(Device, Format, std::max(1, Area.Width / 8), std::max(1, Area.Height / 8), SDL_GPU_SAMPLECOUNT_1, PictureUsage);
		}
		if (bHd2d && Ready.bDepthRead)
		{
			const FFloat2 Scale = SceneProjectionScale(Draw, Area.Width, Area.Height);
			Ready.View.ProjectionScale[0] = Scale.X;
			Ready.View.ProjectionScale[1] = Scale.Y;
			Ready.View.FocusDepth = Draw.SunFocus > 0.0f ? ScenePasses::NearPlane / Draw.SunFocus : 0.0f;
			Ready.View.Sun[0] = Draw.Sun.X;
			Ready.View.Sun[1] = Draw.Sun.Y;
			Ready.View.Sun[2] = Draw.Sun.Z;
			if (!bStretched)
			{
				PrepareShadow(Copy, Ready, Area);
			}
		}
		if (Draw.bWave)
		{
			SDL_GPUTexture* Before = Fit(Ready.BeforeWave, Format, SDL_GPU_SAMPLECOUNT_1, PictureUsage);
			const std::vector<FFloat4> Vertices = SceneWaveVertices(Draw, Ready.Width, Ready.Height);
			const float Width = static_cast<float>(Ready.Width);
			const float Height = static_cast<float>(Ready.Height);
			FFieldPictureDraw Wave;
			Wave.Vertices = Vertices;
			Wave.Placement = FieldScreenPlacement(Ready.Width, Ready.Height);
			Wave.SourcePlacement = {Wave.Placement.X / Width, Wave.Placement.Y / Height, Wave.Placement.Z / Width, Wave.Placement.W / Height};
			Wave.bScissor = true;
			Wave.Scissor = SceneScissor(Draw, Ready.Width, Ready.Height);
			Ready.Wave = Pictures->Prepare(Before, Wave);
		}
		return Ready;
	}

	void FSceneRenderer::DrawPicture(SDL_GPUCommandBuffer* Commands, const FReadyScene& Ready)
	{
		if (!Ready.bReady || Ready.bOver)
		{
			return;
		}
		const FFieldSceneDraw& Draw = *Ready.Draw;
		const FDisplayRect Whole{0, 0, Ready.Width, Ready.Height};
		const FDisplayRect Scissor = SceneScissor(Draw, Ready.Width, Ready.Height);
		// Into the picture, straight or through the samples: on Clear or over what they hold, the samples kept for a later pass or not.
		const auto ColorInto = [&Ready](SDL_GPUTexture* Picture, const FFloat3* Clear, bool bKeepSamples)
		{
			SDL_GPUColorTargetInfo Color{};
			Color.texture = Ready.bMultisampled ? Ready.Samples.Texture.Get() : Picture;
			Color.load_op = Clear != nullptr ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
			if (Clear != nullptr)
			{
				Color.clear_color = SDL_FColor{Clear->X, Clear->Y, Clear->Z, 1.0f};
			}
			Color.store_op = Ready.bMultisampled && !bKeepSamples ? SDL_GPU_STOREOP_RESOLVE : SDL_GPU_STOREOP_STORE;
			Color.resolve_texture = Ready.bMultisampled && !bKeepSamples ? Picture : nullptr;
			return Color;
		};
		SDL_GPUDepthStencilTargetInfo Depth{};
		Depth.texture = Ready.DepthTarget;
		// The depth is reversed: the farthest is 0.
		Depth.clear_depth = 0.0f;
		Depth.load_op = SDL_GPU_LOADOP_CLEAR;
		Depth.store_op = Ready.bDepthRead ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
		Depth.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
		Depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		const auto Runs = [&](const SDL_GPUColorTargetInfo& Color, int32 First, int32 End)
		{
			const SdlKit::FRenderPass Pass(Commands, Color, Ready.Width, Ready.Height, Ready.DepthTarget != nullptr ? &Depth : nullptr);
			DrawRuns(Pass, Ready, Whole, Scissor, First, End, Ready.DepthTarget != nullptr);
		};
		const int32 RunCount = static_cast<int32>(Draw.Runs.size());
		SDL_GPUTexture* Picture = Ready.Picture.Texture.Get();
		if (!Ready.Wave)
		{
			Runs(ColorInto(Picture, &Draw.Background, false), 0, RunCount);
		}
		else
		{
			// The scene drawn so far, then drawn again through the wave's grid (and as it is beside it), then the nearer entries over it.
			Runs(ColorInto(Ready.BeforeWave.Texture.Get(), &Draw.Background, false), 0, Draw.WaveRuns);
			{
				const FFloat3 Black;
				const SdlKit::FRenderPass Pass(Commands, ColorInto(Picture, &Black, true), Ready.Width, Ready.Height);
				Pictures->Draw(Pass, *Ready.Wave, Ready.bMultisampled);
			}
			Runs(ColorInto(Picture, nullptr, false), Draw.WaveRuns, RunCount);
		}
		if (Ready.ShadowTarget != nullptr || Ready.SpriteTarget != nullptr || Ready.GroundTarget != nullptr || Ready.OccluderTarget != nullptr)
		{
			DrawShadow(Commands, Ready);
		}
		// After the characters' and the occluders' own depths are drawn, which it reads.
		if (Ready.OcclusionTarget != nullptr)
		{
			SDL_GPUColorTargetInfo Color{};
			Color.texture = Ready.OcclusionTarget;
			Color.load_op = SDL_GPU_LOADOP_DONT_CARE;
			Color.store_op = SDL_GPU_STOREOP_STORE;
			const SdlKit::FRenderPass Pass(Commands, Color, std::max(1, Ready.Area.Width / 3), std::max(1, Ready.Area.Height / 3));
			Passes->Hd2dOcclusion(Pass, Ready.DepthTarget, Ready.OccluderTarget, Ready.SpriteTarget, Ready.Width, Ready.Height, Ready.View, Ready.Draw->FloorUp);
		}
		if (Ready.GlowTarget != nullptr)
		{
			SDL_GPUColorTargetInfo Color{};
			Color.texture = Ready.GlowTarget;
			Color.load_op = SDL_GPU_LOADOP_DONT_CARE;
			Color.store_op = SDL_GPU_STOREOP_STORE;
			const SdlKit::FRenderPass Pass(Commands, Color, std::max(1, Ready.Area.Width / 8), std::max(1, Ready.Area.Height / 8));
			Passes->Hd2dGlow(Pass, Picture, Ready.bDepthRead ? Ready.DepthTarget : nullptr, Ready.Width, Ready.Height);
		}
	}

	void FSceneRenderer::Draw(const SdlKit::FRenderPass& Pass, const FReadyScene& Ready)
	{
		if (!Ready.bReady)
		{
			return;
		}
		if (Ready.bOver)
		{
			DrawRuns(Pass, Ready, Ready.Area, Ready.Area, 0, static_cast<int32>(Ready.Draw->Runs.size()), false);
			return;
		}
		if (bHd2d)
		{
			Passes->Hd2d(Pass, Ready.Picture.Texture.Get(), Ready.bDepthRead ? Ready.DepthTarget : nullptr, Ready.GlowTarget, Ready.OcclusionTarget, Ready.ShadowTarget, Ready.SpriteTarget, Ready.GroundTarget, Ready.Area, Ready.Factor,
				Hd2dStrengths, Ready.View);
			return;
		}
		Passes->Copy(Pass, Ready.Picture.Texture.Get(), Ready.Area, Ready.Area.X, Ready.Area.Y, Ready.Factor);
	}

	namespace
	{
	}

	void FSceneRenderer::PrepareShadow(SDL_GPUCopyPass* Copy, FReadyScene& Ready, const FDisplayRect& Area)
	{
		const FFieldSceneDraw& Draw = *Ready.Draw;
		if (!ShadowPipeline)
		{
			// The scene's own shaders: their colour goes nowhere, their discarded texels leave no depth.
			SDL_GPUGraphicsPipelineCreateInfo Info{};
			Info.vertex_shader = VertexShader.Get();
			// The version that knows replaced texels serves with none bound too.
			Info.fragment_shader = PixelShaderFor(ScenePixelShader(EFieldTextureFilter::Nearest, EFieldTextureFilter::Nearest, true), false);
			Info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
			Info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
			Info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
			Info.rasterizer_state.enable_depth_clip = true;
			Info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
			Info.depth_stencil_state.enable_depth_test = true;
			Info.depth_stencil_state.enable_depth_write = true;
			Info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
			Info.target_info.depth_stencil_format = DepthFormat;
			Info.target_info.has_depth_stencil_target = true;
			ShadowPipeline = SdlKit::FGpuPipeline(Device, SDL_CreateGPUGraphicsPipeline(Device, &Info));
			if (!ShadowPipeline)
			{
				SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Shadows cannot be drawn: %s", SDL_GetError());
				return;
			}
		}
		// These passes' own polygons, the mesh's and then the frame's, read as one list: sprites stand where they are, not at
		// their ordering-table entries' depths, and nothing is left out for facing away, or walls would cast no shadow.
		const std::span<const FFieldScenePolygonState> States = static_cast<const FSceneMesh&>(*Ready.Mesh).Mesh().States();
		std::vector<FFieldScenePolygonState> Polygons(States.begin(), States.end());
		Polygons.insert(Polygons.end(), Draw.DynamicPolygons.begin(), Draw.DynamicPolygons.end());
		for (FFieldScenePolygonState& Polygon : Polygons)
		{
			Polygon.Flags &= ((1u << FieldPolygonFlags::EntryShift) - 1) & ~FieldPolygonFlags::OneSided;
		}
		if (!Ready.ShadowPolygons.SendList(Device, Copy, Polygons))
		{
			return;
		}
		// The characters' pixels: their quads' own corners, the children's models being solid already.
		const FSceneMesh& Mesh = static_cast<const FSceneMesh&>(*Ready.Mesh);
		const uint32 MeshCorners = Mesh.Mesh().Corners();
		const uint32 MeshPolygons = Mesh.Mesh().Polygons();
		std::vector<uint32> Characters;
		for (uint32 At = 0; At + 2 < Draw.DynamicCorners.size(); At += 3)
		{
			const FFieldSceneCorner& Corner = Draw.DynamicCorners[At];
			if (Corner.Polygon < MeshPolygons || Corner.Object < static_cast<uint32>(Draw.FirstSpriteRow) / 3)
			{
				continue;
			}
			const FFieldScenePolygonState& State = Draw.DynamicPolygons[Corner.Polygon - MeshPolygons];
			// A standing character's own quads stand at an entry; its shadow on the floor does not.
			if ((State.Flags & FieldPolygonFlags::Sprite) != 0 && State.Flags >> FieldPolygonFlags::EntryShift != 0)
			{
				Characters.insert(Characters.end(), {MeshCorners + At, MeshCorners + At + 1, MeshCorners + At + 2});
			}
		}
		if (!Characters.empty() && Ready.SpriteOrder.SendList(Device, Copy, Characters))
		{
			// Every drawn texel: many palettes mark a character's as semi-transparent, though it is drawn solid.
			Ready.SpriteRuns = {{0, static_cast<uint32>(Characters.size()), static_cast<uint8>(EFieldPass::Opaque)}};
			Ready.SpriteTarget = Ready.Sprites.Fit(Device, DepthFormat, Area.Width * Ready.Factor, Area.Height * Ready.Factor, SDL_GPU_SAMPLECOUNT_1,
				SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
		}

		if (Hd2dStrengths.Shadows > 0.0f && !Draw.GroundOrder.empty() && Ready.GroundOrder.SendList(Device, Copy, Draw.GroundOrder))
		{
			Ready.GroundRuns = {{0, static_cast<uint32>(Draw.GroundOrder.size()), static_cast<uint8>(EFieldPass::Opaque)}};
			Ready.GroundTarget = Ready.Ground.Fit(Device, DepthFormat, Area.Width * Ready.Factor, Area.Height * Ready.Factor, SDL_GPU_SAMPLECOUNT_1,
				SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
		}

		if (Hd2dStrengths.Shading > 0.0f && !Draw.OccluderOrder.empty() && Ready.OccluderOrder.SendList(Device, Copy, Draw.OccluderOrder))
		{
			const int32 Width = std::max(1, Area.Width / 3);
			const int32 Height = std::max(1, Area.Height / 3);
			Ready.OccluderRuns = {{0, static_cast<uint32>(Draw.OccluderOrder.size()), static_cast<uint8>(EFieldPass::Opaque)}};
			Ready.OccluderTarget = Ready.Occluders.Fit(Device, DepthFormat, Width, Height, SDL_GPU_SAMPLECOUNT_1,
				SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
			if (Ready.OccluderTarget != nullptr)
			{
				Ready.OcclusionTarget = Ready.Occlusion.Fit(Device, FPicturePasses::OcclusionFormat, Width, Height, SDL_GPU_SAMPLECOUNT_1,
					SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
			}
		}

		const float Focus = Draw.SunFocus;
		if (Hd2dStrengths.Shadows <= 0.0f || Draw.ShadowRuns.empty() || Focus <= 0.0f)
		{
			return;
		}
		// Half the width of the ground the map covers, in steps, so that its texels do not change size as the camera moves.
		const float Wanted = 1.6f * Focus / std::max(Ready.View.ProjectionScale[0], 0.1f);
		// Kept until what is wanted leaves it well behind: at a step's edge the map would otherwise change size from frame to frame.
		if (Wanted > ShadowHalf || Wanted < ShadowHalf / 1.6f)
		{
			ShadowHalf = std::pow(1.3f, std::ceil(std::log(Wanted) / std::log(1.3f)));
		}
		const float Half = ShadowHalf;
		// The sun is so far off that its camera is as good as parallel: from near by, a shadow's edge moved against the map's
		// texels whenever the camera did. Only a floating-point depth is fine enough from so far.
		const float Distance = (DepthFormat == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT ? 512.0f : 8.0f) * Half;
		std::array<std::array<float, 4>, 3> Rows;
		if (!FieldShadowRows(Draw, Half, Distance, Rows))
		{
			return;
		}
		for (std::size_t Row = 0; Row < 3; ++Row)
		{
			std::copy(Rows[Row].begin(), Rows[Row].end(), std::begin(Ready.View.LightRows[Row]));
		}
		// Each object straight to the sun's camera.
		std::vector<FFloat4> Objects(Draw.Objects.size());
		for (std::size_t First = 0; First + 2 < Draw.Objects.size(); First += 3)
		{
			for (std::size_t Row = 0; Row < 3; ++Row)
			{
				const float* Light = Ready.View.LightRows[Row];
				const FFloat4& X = Draw.Objects[First];
				const FFloat4& Y = Draw.Objects[First + 1];
				const FFloat4& Z = Draw.Objects[First + 2];
				Objects[First + Row] = FFloat4(Light[0] * X.X + Light[1] * Y.X + Light[2] * Z.X, Light[0] * X.Y + Light[1] * Y.Y + Light[2] * Z.Y,
					Light[0] * X.Z + Light[1] * Y.Z + Light[2] * Z.Z, Light[0] * X.W + Light[1] * Y.W + Light[2] * Z.W + Light[3]);
			}
		}
		// The characters' casters are brought as far towards the sun as the receivers are lifted (Hd2d.hlsl), so their shadows
		// start at their feet. They shade no sprite, so nothing of theirs can shade itself.
		const float Bias = 0.006f * Half;
		for (std::size_t First = static_cast<std::size_t>(Draw.FirstSpriteRow); First + 2 < Objects.size(); First += 3)
		{
			Objects[First + 2].W -= 3.0f * Bias;
		}
		SDL_GPUTexture* Map = Ready.Shadow.Fit(Device, DepthFormat, FieldShadowMapSize, FieldShadowMapSize, SDL_GPU_SAMPLECOUNT_1,
			SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
		if (Map == nullptr || !Ready.ShadowObjects.SendList(Device, Copy, Objects) || !Ready.ShadowOrder.SendList(Device, Copy, Draw.ShadowOrder))
		{
			return;
		}
		Ready.ShadowTarget = Map;
		Ready.View.LightScale = Distance / Half;
		Ready.View.Bias = Bias;
	}

	void FSceneRenderer::DrawShadow(SDL_GPUCommandBuffer* Commands, const FReadyScene& Ready)
	{
		if (Ready.OccluderTarget != nullptr)
		{
			DrawDepth(Commands, Ready, Ready.OccluderTarget, Ready.OccluderOrder.Get(), Ready.Objects.Get(),
				{Ready.View.ProjectionScale[0], Ready.View.ProjectionScale[1]}, Ready.OccluderRuns);
		}
		if (Ready.SpriteTarget != nullptr)
		{
			DrawDepth(Commands, Ready, Ready.SpriteTarget, Ready.SpriteOrder.Get(), Ready.Objects.Get(),
				{Ready.View.ProjectionScale[0], Ready.View.ProjectionScale[1]}, Ready.SpriteRuns);
		}
		if (Ready.GroundTarget != nullptr)
		{
			DrawDepth(Commands, Ready, Ready.GroundTarget, Ready.GroundOrder.Get(), Ready.Objects.Get(),
				{Ready.View.ProjectionScale[0], Ready.View.ProjectionScale[1]}, Ready.GroundRuns);
		}
		if (Ready.ShadowTarget != nullptr)
		{
			DrawDepth(Commands, Ready, Ready.ShadowTarget, Ready.ShadowOrder.Get(), Ready.ShadowObjects.Get(),
				{Ready.View.LightScale, Ready.View.LightScale}, Ready.Draw->ShadowRuns);
		}
	}

	void FSceneRenderer::DrawDepth(SDL_GPUCommandBuffer* Commands, const FReadyScene& Ready, SDL_GPUTexture* Target, SDL_GPUBuffer* Order,
		SDL_GPUBuffer* Objects, FFloat2 ProjectionScale, std::span<const FFieldDrawRun> Runs)
	{
		const FSceneMesh& Mesh = static_cast<const FSceneMesh&>(*Ready.Mesh);
		const FVramTexture& Vram = static_cast<const FVramTexture&>(*Ready.Vram);
		SDL_GPUDepthStencilTargetInfo Depth{};
		Depth.texture = Target;
		Depth.cycle = true;
		Depth.clear_depth = 0.0f;
		Depth.load_op = SDL_GPU_LOADOP_CLEAR;
		Depth.store_op = SDL_GPU_STOREOP_STORE;
		Depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		Depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass* Pass = SDL_BeginGPURenderPass(Commands, nullptr, 0, &Depth);
		SDL_BindGPUGraphicsPipeline(Pass, ShadowPipeline.Get());
		SDL_GPUBuffer* const VertexStorage[VertexBuffers] = {Mesh.Corners(), Ready.DynamicCorners.Get(), Order, Objects,
			Ready.Colors.Get(), Mesh.Polygons(), Ready.ShadowPolygons.Get()};
		SDL_BindGPUVertexStorageBuffers(Pass, 0, VertexStorage, VertexBuffers);
		const FVramTexture::FUpscaled Upscaled = Vram.Upscaled();
		const SDL_GPUTextureSamplerBinding Textures[OwnTextures] = {
			Common->ReadNearest(Vram.Units()),
			Common->ReadNearest(Upscaled.Indexed4 != nullptr ? Upscaled.Indexed4 : Vram.Units()),
			Common->ReadNearest(Upscaled.Indexed8 != nullptr ? Upscaled.Indexed8 : Vram.Units()),
		};
		const auto Replacements = Vram.Replacements().Bindings(*Common, Vram.Units());
		SDL_BindGPUVertexSamplers(Pass, 0, Replacements.data(), static_cast<Uint32>(FReplacementTextures::Tables));
		SDL_BindGPUFragmentSamplers(Pass, 0, Textures, OwnTextures);
		SDL_BindGPUFragmentSamplers(Pass, OwnTextures, Replacements.data(), static_cast<Uint32>(Replacements.size()));

		FVertexParameters VertexParameters;
		VertexParameters.ProjectionScale = ProjectionScale;
		VertexParameters.StaticCorners = Mesh.Mesh().Corners();
		// No static polygons: ShadowPolygons holds them all.
		VertexParameters.StaticPolygons = 0;
		FPixelParameters PixelParameters;
		// Only the shape counts: the nearest texel will do.
		PixelParameters.Filter = static_cast<uint32>(EFieldTextureFilter::Nearest);
		PixelParameters.SpriteFilter = PixelParameters.Filter;
		PixelParameters.Replacements = Vram.Replacements().Parameters();
		VertexParameters.Replacements = PixelParameters.Replacements;
		PixelParameters.ColorScale = 1.0f;
		PixelParameters.OutputAlpha = 1.0f;
		for (const FFieldDrawRun& Run : Runs)
		{
			VertexParameters.FirstVertex = Run.FirstVertex;
			SDL_PushGPUVertexUniformData(Commands, 0, &VertexParameters, sizeof(VertexParameters));
			PixelParameters.DrawPass = Run.Pass;
			SDL_PushGPUFragmentUniformData(Commands, 0, &PixelParameters, sizeof(PixelParameters));
			SDL_DrawGPUPrimitives(Pass, Run.VertexCount / 3 * 3, 1, 0, 0);
		}
		SDL_EndGPURenderPass(Pass);
	}

	void FSceneRenderer::DrawRuns(const SdlKit::FRenderPass& Pass, const FReadyScene& Ready, const FDisplayRect& Area, const FDisplayRect& Scissor,
		int32 First, int32 End, bool bDepth)
	{
		const FFieldSceneDraw& Draw = *Ready.Draw;
		if (First >= End || Scissor.Width <= 0 || Scissor.Height <= 0 || !Pass.SetTarget(ToSdl(Area)))
		{
			return;
		}
		if (!(Scissor == Area))
		{
			const SDL_Rect Clip{Scissor.X, Scissor.Y, Scissor.Width, Scissor.Height};
			SDL_SetGPUScissor(Pass.Handle(), &Clip);
		}
		const FSceneMesh& Mesh = static_cast<const FSceneMesh&>(*Ready.Mesh);
		const FVramTexture& Vram = static_cast<const FVramTexture&>(*Ready.Vram);
		SDL_GPUBuffer* const VertexStorage[VertexBuffers] = {Mesh.Corners(), Ready.DynamicCorners.Get(), Ready.Order.Get(), Ready.Objects.Get(), Ready.Colors.Get(),
			Mesh.Polygons(), Ready.DynamicPolygons.Get()};

		FVertexParameters VertexParameters;
		VertexParameters.TickDepth = Draw.TickDepth;
		VertexParameters.FloorUp = Draw.FloorUp;
		VertexParameters.ProjectionScale = SceneProjectionScale(Draw, Area.Width, Area.Height);
		VertexParameters.StaticCorners = Mesh.Mesh().Corners();
		VertexParameters.StaticPolygons = Mesh.Mesh().Polygons();
		FPixelParameters PixelParameters;
		const FVramTexture::FUpscaled Upscaled = Vram.Upscaled();
		// A VRAM not set to upscale (IDisplayVram::SetUpscaled) is drawn crisp.
		const auto FilterOf = [&Upscaled](EFieldTextureFilter Filter)
		{
			return Filter == EFieldTextureFilter::Upscaled && Upscaled.Indexed4 == nullptr ? EFieldTextureFilter::Crisp : Filter;
		};
		PixelParameters.Filter = static_cast<uint32>(FilterOf(Draw.Filter));
		PixelParameters.SpriteFilter = static_cast<uint32>(FilterOf(Draw.SpriteFilter));
		const SDL_GPUTextureSamplerBinding Textures[OwnTextures] = {
			Common->ReadNearest(Vram.Units()),
			Common->ReadNearest(Upscaled.Indexed4 != nullptr ? Upscaled.Indexed4 : Vram.Units()),
			Common->ReadNearest(Upscaled.Indexed8 != nullptr ? Upscaled.Indexed8 : Vram.Units()),
		};
		const auto Replacements = Vram.Replacements().Bindings(*Common, Vram.Units());
		PixelParameters.Replacements = Vram.Replacements().Parameters();
		VertexParameters.Replacements = PixelParameters.Replacements;
		const FScenePixelShader Pixels = ScenePixelShader(FilterOf(Draw.Filter), FilterOf(Draw.SpriteFilter), PixelParameters.Replacements.Count != 0);
		SDL_GPUGraphicsPipeline* Bound = nullptr;
		for (const FSceneRunDraw& Run : SceneRunDraws(Draw, First, End))
		{
			SDL_GPUGraphicsPipeline* Pipeline = PipelineFor(Run, Pixels, Ready.bMultisampled, bDepth);
			if (Pipeline == nullptr)
			{
				continue;
			}
			if (Pipeline != Bound)
			{
				SDL_BindGPUGraphicsPipeline(Pass.Handle(), Pipeline);
				SDL_BindGPUVertexStorageBuffers(Pass.Handle(), 0, VertexStorage, VertexBuffers);
				SDL_BindGPUVertexSamplers(Pass.Handle(), 0, Replacements.data(), static_cast<Uint32>(FReplacementTextures::Tables));
				if (!Run.bWhole)
				{
					SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, Textures, OwnTextures);
					SDL_BindGPUFragmentSamplers(Pass.Handle(), OwnTextures, Replacements.data(), static_cast<Uint32>(Replacements.size()));
				}
				Bound = Pipeline;
			}
			if (bDepth)
			{
				SDL_SetGPUStencilReference(Pass.Handle(), Run.StencilReference);
			}
			VertexParameters.FirstVertex = Run.FirstVertex;
			VertexParameters.EntryMargin = Run.EntryMargin;
			VertexParameters.SlopeMargin = Run.bSlopeMargin ? 1 : 0;
			VertexParameters.ShadowHeights = Run.ShadowHeights;
			// The depth alone draws no texel.
			VertexParameters.Replacements.Count = Run.bWhole ? 0 : PixelParameters.Replacements.Count;
			SDL_PushGPUVertexUniformData(Pass.Commands(), 0, &VertexParameters, sizeof(VertexParameters));
			if (!Run.bWhole)
			{
				PixelParameters.DrawPass = Run.Pass;
				PixelParameters.ColorScale = Run.ColorScale;
				PixelParameters.OutputAlpha = Run.OutputAlpha;
				SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, &PixelParameters, sizeof(PixelParameters));
			}
			SDL_DrawGPUPrimitives(Pass.Handle(), Run.VertexCount / 3 * 3, 1, 0, 0);
		}
	}

	SDL_GPUShader* FSceneRenderer::PixelShaderFor(const FScenePixelShader& Pixels, bool bMultisampled)
	{
		const std::size_t Index = Pixels.Index() + (bMultisampled ? FScenePixelShader::Count : 0);
		SdlKit::FGpuShader& Shader = PixelShaders[Index];
		if (!Shader)
		{
			Shader = SdlKit::FGpuShader(Device, SdlKit::CreateShader(Device, PixelShaderCodes[Index], SDL_GPU_SHADERSTAGE_FRAGMENT, Bindings(PixelTextures, 0)));
		}
		return Shader.Get();
	}

	SDL_GPUGraphicsPipeline* FSceneRenderer::PipelineFor(const FSceneRunDraw& Draw, const FScenePixelShader& Pixels, bool bMultisampled, bool bDepth)
	{
		const uint32 Shader = Draw.bWhole ? FScenePixelShader::Count : Pixels.Index();
		const uint64 Key = (bDepth ? Draw.Depth.Key() : 0) | static_cast<uint32>(Draw.Blend) << 24 | (bMultisampled ? 1u << 28 : 0) | (bDepth ? 1u << 29 : 0)
			| static_cast<uint64>(Shader) << 32;
		const auto [Kept, bNew] = Pipelines.try_emplace(Key);
		if (bNew)
		{
			SDL_GPUColorTargetDescription Target{};
			Target.format = Format;
			Target.blend_state = BlendState(BlendOf(Draw.Blend));
			SDL_GPUGraphicsPipelineCreateInfo Info{};
			Info.vertex_shader = VertexShader.Get();
			Info.fragment_shader = Draw.bWhole ? DepthPixelShader.Get() : PixelShaderFor(Pixels, bMultisampled);
			Info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
			Info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
			Info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
			// As Unreal's rasterizer: what lies nearer than the near plane is cut off there.
			Info.rasterizer_state.enable_depth_clip = true;
			Info.multisample_state.sample_count = bMultisampled ? Multisampled : SDL_GPU_SAMPLECOUNT_1;
			Info.target_info.color_target_descriptions = &Target;
			Info.target_info.num_color_targets = 1;
			if (bDepth)
			{
				Info.depth_stencil_state = DepthStateOf(Draw.Depth);
				Info.target_info.depth_stencil_format = DepthFormat;
				Info.target_info.has_depth_stencil_target = true;
			}
			Kept->second = SdlKit::FGpuPipeline(Device, SDL_CreateGPUGraphicsPipeline(Device, &Info));
			if (!Kept->second)
			{
				SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "A part of the 3D scenes cannot be drawn: %s", SDL_GetError());
			}
		}
		return Kept->second.Get();
	}
}
