// HD-2D's ambient occlusion, gathered into a picture half the output's size that Hd2d.hlsl reads smoothly: soft darkening
// where surfaces meet (feet of walls, steps, rocks and characters). Red is how much is occluded, green the depth it was
// found at, so that the reader does not carry it over an edge.
//
// No surface's tilt is taken from the depth, which along the ground's polygon edges gives wrong ones. In each direction
// the two sides are compared: across a flat surface, however tilted, one rises toward the eye as much as the other falls.

#include "SdlBindings.hlsli"

SDL_PIXEL_TEXTURE(float4, SceneDepth, 0);
// The characters alone, at their true depths.
SDL_PIXEL_TEXTURE(float4, SpriteDepth, 1);

cbuffer FHd2dOcclusionParameters : register(b0, space3)
{
	float2 SourceSize;
	float2 TargetSize;
	float2 ProjectionScale;
	int HasSprites;
};

static const int DirectionCount = 6;
static const int StepCount = 4;

float DepthAt(float2 At)
{
	const int2 Last = int2(SourceSize) - int2(1, 1);
	const int3 Texel = int3(clamp(int2(At), int2(0, 0), Last), 0);
	const float Depth = SceneDepth.Load(Texel).r;
	if (HasSprites == 0 || Depth <= 0.0)
	{
		return Depth;
	}
	// A character stands at its ordering-table entry in the scene's depth; unless something well in front covers it.
	const float True = SpriteDepth.Load(Texel).r;
	return True > 0.0 && Depth <= True * 1.25 ? True : Depth;
}

float3 ViewAt(float2 At, float Depth)
{
	const float2 Ndc = At / SourceSize * float2(2.0, -2.0) + float2(-1.0, 1.0);
	const float Z = 1.0 / Depth;
	return float3(Ndc.x * Z / ProjectionScale.x, -Ndc.y * Z / ProjectionScale.y, Z);
}

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const float2 Pixel = floor(Position.xy / TargetSize * SourceSize) + 0.5;
	float Depth = DepthAt(Pixel);
	if (Depth <= 0.0)
	{
		return float4(0.0, 0.0, 0.0, 0.0);
	}
	// A crack a pixel or two wide is filled from its sides; across a flat surface this changes nothing.
	Depth = max(Depth, min(DepthAt(Pixel - float2(2.0, 0.0)), DepthAt(Pixel + float2(2.0, 0.0))));
	Depth = max(Depth, min(DepthAt(Pixel - float2(0.0, 2.0)), DepthAt(Pixel + float2(0.0, 2.0))));
	const float3 Here = ViewAt(Pixel, Depth);
	const float3 Eye = -normalize(Here);
	// 24 pixels of a 270-line picture, in scene pixels, and how far that reaches at this depth.
	const float Radius = SourceSize.y / 270.0 * 24.0;
	const float Range = 1.5 * 2.0 * Radius * Here.z / (ProjectionScale.y * SourceSize.y);
	// Each pixel of a 4 x 4 block turns and spaces its samples differently; the reader averages the block.
	const int2 Block = int2(Position.xy) & 3;
	const float Turn = float((Block.x * 4 + Block.y * 5) & 15) / 16.0;
	const float Shift = float((Block.x * 7 + Block.y * 2 + 3) & 15) / 16.0;
	float Sum = 0.0;
	[unroll] for (int Index = 0; Index < DirectionCount; ++Index)
	{
		const float Angle = 3.14159265 * (float(Index) + Turn) / float(DirectionCount);
		const float2 Along = float2(cos(Angle), sin(Angle));
		float Most = 0.0;
		[unroll] for (int Step = 0; Step < StepCount; ++Step)
		{
			const float Part = (float(Step) + 0.25 + 0.75 * Shift) / float(StepCount);
			const float2 Offset = round(Along * max(Radius * Part, 2.0));
			const float One = DepthAt(Pixel + Offset);
			const float Other = DepthAt(Pixel - Offset);
			if (One > 0.0 && Other > 0.0)
			{
				const float3 ToOne = ViewAt(Pixel + Offset, One) - Here;
				const float3 ToOther = ViewAt(Pixel - Offset, Other) - Here;
				const float OneLength = max(length(ToOne), 0.0001);
				const float OtherLength = max(length(ToOther), 0.0001);
				const float Rise = dot(ToOne, Eye) / OneLength + dot(ToOther, Eye) / OtherLength;
				// What is much farther off than the radius does not count: no halo around what stands in front.
				const float Near = saturate(2.0 - 2.0 * OneLength / Range) * saturate(2.0 - 2.0 * OtherLength / Range);
				// The nearer the sample the more it counts, so the darkening fades out instead of ending in an edge.
				Most = max(Most, saturate(Rise - 0.15) * Near * (1.0 - 0.6 * Part * Part));
			}
		}
		Sum += Most;
	}
	return float4(saturate(Sum * (2.4 / float(DirectionCount))), Depth, 0.0, 1.0);
}
