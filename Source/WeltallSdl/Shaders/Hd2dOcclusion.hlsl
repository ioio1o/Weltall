// HD-2D's ambient occlusion, gathered into a small picture that Hd2d.hlsl reads smoothly: the ground darkens softly where
// walls, rocks and things stand on it. Only those steep faces occlude (the second depth picture holds them alone), so
// the ground's own edges never do. Red is the occlusion of a pixel of ground, green 1 there: elsewhere both are 0, so that
// the reader averages the ground's alone.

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

static const int TapCount = 12;

float3 ViewAt(float2 At, float Depth)
{
	const float2 Ndc = At / SourceSize * float2(2.0, -2.0) + float2(-1.0, 1.0);
	const float Z = 1.0 / Depth;
	return float3(Ndc.x * Z / ProjectionScale.x, -Ndc.y * Z / ProjectionScale.y, Z);
}

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const float2 Pixel = floor(Position.xy / TargetSize * SourceSize) + 0.5;
	const float Depth = SceneDepth.Load(int3(int2(Pixel), 0)).r;
	const float Stood = OccluderDepth.Load(int3(int2(Position.xy), 0)).r;
	// Nothing there, a face that occludes, or a character.
	if (Depth <= 0.0 || Stood >= Depth * 0.99)
	{
		return float4(0.0, 0.0, 0.0, 0.0);
	}
	if (HasSprites != 0)
	{
		const float True = SpriteDepth.Load(int3(int2(Pixel), 0)).r;
		if (True > 0.0 && Depth <= True * 1.25)
		{
			return float4(0.0, 0.0, 0.0, 0.0);
		}
	}
	const float3 Here = ViewAt(Pixel, Depth);
	// 24 pixels of a 270-line picture, in the target's pixels, and how far that reaches at this depth.
	const float Radius = TargetSize.y / 270.0 * 24.0;
	const float Range = 3.0 * (24.0 / 270.0) * Here.z / ProjectionScale.y;
	const int2 Last = int2(TargetSize) - int2(1, 1);
	// Neighbouring pixels turn their taps differently; the reader averages them.
	const int2 Block = int2(Position.xy) & 1;
	const float Turn = float(Block.x * 2 + (Block.x ^ Block.y)) * 0.6;
	float Sum = 0.0;
	[unroll] for (int Index = 0; Index < TapCount; ++Index)
	{
		const float Part = sqrt((float(Index) + 0.5) / float(TapCount));
		const float Angle = float(Index) * 2.39996 + Turn;
		const int2 At = clamp(int2(Position.xy + float2(cos(Angle), sin(Angle)) * (Radius * Part)), int2(0, 0), Last);
		const float Found = OccluderDepth.Load(int3(At, 0)).r;
		if (Found > 0.0)
		{
			const float3 To = ViewAt((float2(At) + 0.5) / TargetSize * SourceSize, Found) - Here;
			const float Length = max(length(To), 0.0001);
			// Only what rises above the ground here, and not what is much farther off than the radius.
			Sum += saturate((dot(To, Up) / Length - 0.1) * 2.0) * saturate(2.0 - 2.0 * Length / Range) * (1.0 - 0.4 * Part * Part);
		}
	}
	return float4(saturate(Sum * (5.0 / float(TapCount))), 1.0, 0.0, 1.0);
}
