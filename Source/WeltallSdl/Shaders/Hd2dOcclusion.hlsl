// HD-2D's ambient occlusion, gathered into a small picture that Hd2d.hlsl reads smoothly: where walls, rocks and things
// stand on the ground, both darken softly, the ground about their foot and their own lowest part. Only steep faces occlude
// the ground (the second depth picture holds them alone), so the ground's own edges never do. Red is the occlusion, green
// 1 where it was found: elsewhere (characters, nothing drawn) both are 0, so that the reader leaves those out.

#include "SdlBindings.hlsli"

SDL_PIXEL_TEXTURE(float4, SceneDepth, 0);
SDL_PIXEL_TEXTURE(float4, OccluderDepth, 1);
// The characters alone, at their true depths.
SDL_PIXEL_TEXTURE(float4, SpriteDepth, 2);

cbuffer FHd2dOcclusionParameters : register(b0, space3)
{
	float2 SourceSize;
	float2 TargetSize;
	float2 ProjectionScale;
	int HasSprites;
	int Padding;
	float3 Up;
};

static const int TapCount = 20;
static const int DownCount = 12;
// How far about a foot the darkening reaches, in pixels of a 270-line picture.
static const float Reach = 18.0;

float3 ViewAt(float2 At, float Depth)
{
	const float2 Ndc = At / SourceSize * float2(2.0, -2.0) + float2(-1.0, 1.0);
	const float Z = 1.0 / Depth;
	return float3(Ndc.x * Z / ProjectionScale.x, -Ndc.y * Z / ProjectionScale.y, Z);
}

// Whether the pixel At of the scene shows a character: its depth there is its ordering-table entry's, not its own.
bool IsSprite(float2 At, float Depth)
{
	if (HasSprites == 0)
	{
		return false;
	}
	const float True = SpriteDepth.Load(int3(int2(At), 0)).r;
	return True > 0.0 && Depth <= True * 1.25;
}

// How much of a standing face's point the ground at its foot hides: the less the higher it stands. Going straight down
// from it, the first place where ground is seen at or before the point is the foot.
float FootOf(float3 Here)
{
	const float Height = 2.0 * (Reach / 270.0) * Here.z / ProjectionScale.y;
	float Found = 0.0;
	float Before = 0.0;
	[unroll] for (int Step = 1; Step <= DownCount; ++Step)
	{
		const float3 Point = Here - Up * (Height * float(Step) / float(DownCount));
		const float2 Ndc = float2(Point.x * ProjectionScale.x, -Point.y * ProjectionScale.y) / max(Point.z, 0.001);
		const float2 Uv = Ndc * float2(0.5, -0.5) + 0.5;
		const int2 Texel = clamp(int2(Uv * TargetSize), int2(0, 0), int2(TargetSize) - int2(1, 1));
		const float2 At = floor((float2(Texel) + 0.5) / TargetSize * SourceSize) + 0.5;
		const float Scene = SceneDepth.Load(int3(int2(At), 0)).r;
		const float Stood = OccluderDepth.Load(int3(Texel, 0)).r;
		// How far the point lies behind what is seen there.
		const float Behind = Scene > 0.0 ? Point.z - 1.0 / Scene : -1.0;
		// Ground seen there, not something well in front that only covers the place.
		const bool bGround = Scene > 0.0 && Stood < Scene * 0.99 && Behind > -0.02 * Height && Behind < 3.0 * Height && !IsSprite(At, Scene);
		// The first found counts; the depth it lies behind places the foot between this step and the last.
		if (bGround && Found == 0.0)
		{
			const float Part = saturate(Behind / max(Behind - Before, 0.0001));
			Found = 1.0 - (float(Step) - Part) / float(DownCount);
		}
		Before = min(Behind, 0.0);
	}
	return Found;
}

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const float2 Pixel = floor(Position.xy / TargetSize * SourceSize) + 0.5;
	const float Depth = SceneDepth.Load(int3(int2(Pixel), 0)).r;
	const float Stood = OccluderDepth.Load(int3(int2(Position.xy), 0)).r;
	// Nothing there, or a character.
	if (Depth <= 0.0 || IsSprite(Pixel, Depth))
	{
		return float4(0.0, 0.0, 0.0, 0.0);
	}
	const float3 Here = ViewAt(Pixel, Depth);
	// A standing face: darkened towards its foot.
	if (Stood >= Depth * 0.99)
	{
		return float4(FootOf(Here) * 0.85, 1.0, 0.0, 1.0);
	}
	// The ground: darkened about what stands on it.
	const float Radius = TargetSize.y / 270.0 * Reach;
	const float Range = 3.0 * (Reach / 270.0) * Here.z / ProjectionScale.y;
	const int2 Last = int2(TargetSize) - int2(1, 1);
	float Sum = 0.0;
	[unroll] for (int Index = 0; Index < TapCount; ++Index)
	{
		const float Part = sqrt((float(Index) + 0.5) / float(TapCount));
		const float Angle = float(Index) * 2.39996;
		const int2 At = clamp(int2(Position.xy + float2(cos(Angle), sin(Angle)) * (Radius * Part)), int2(0, 0), Last);
		const float Found = OccluderDepth.Load(int3(At, 0)).r;
		if (Found > 0.0)
		{
			const float3 To = ViewAt((float2(At) + 0.5) / TargetSize * SourceSize, Found) - Here;
			const float Length = max(length(To), 0.0001);
			// Only what rises above the ground here, and not what is much farther off than the radius.
			Sum += saturate((dot(To, Up) / Length - 0.1) * 2.0) * saturate(2.0 - 2.0 * Length / Range) * (1.0 - 0.7 * Part * Part);
		}
	}
	return float4(saturate(Sum * (5.0 / float(TapCount))), 1.0, 0.0, 1.0);
}
