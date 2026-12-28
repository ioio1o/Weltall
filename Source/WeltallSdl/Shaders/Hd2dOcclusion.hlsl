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

static const int AroundCount = 8;
static const int OutCount = 4;
static const int DownCount = 8;
// How far about a foot the darkening reaches, in pixels of a 270-line picture.
static const float Reach = 12.0;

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

// How much of the ground at a point the things standing on it hide. Points about it are tried, measured along the ground
// and lifted a little off it: one that lies behind a standing face as seen is inside or past a thing. Measured so, the
// darkening stays at the foot whichever way the camera looks.
float Around(float3 Here)
{
	const float Radius = 2.0 * (Reach / 270.0) * Here.z / ProjectionScale.y;
	// Two directions along the ground.
	const float3 Side = normalize(cross(Up, abs(Up.z) < 0.9 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0)));
	const float3 Along = cross(Up, Side);
	const float Far[OutCount] = {0.15, 0.35, 0.6, 0.9};
	// Falling off by small steps, so that no ring shows where one distance ends.
	const float Share[OutCount] = {0.9, 0.72, 0.48, 0.22};
	float Sum = 0.0;
	[unroll] for (int Index = 0; Index < AroundCount; ++Index)
	{
		const float Angle = (float(Index) + 0.5) * (6.2831853 / float(AroundCount));
		const float3 Way = Side * cos(Angle) + Along * sin(Angle);
		float Most = 0.0;
		[unroll] for (int Out = 0; Out < OutCount; ++Out)
		{
			const float3 Point = Here + Way * (Radius * Far[Out]) + Up * (Radius * 0.3);
			const float2 Ndc = float2(Point.x * ProjectionScale.x, -Point.y * ProjectionScale.y) / max(Point.z, 0.001);
			const int2 Texel = clamp(int2((Ndc * float2(0.5, -0.5) + 0.5) * TargetSize), int2(0, 0), int2(TargetSize) - int2(1, 1));
			const float Stood = OccluderDepth.Load(int3(Texel, 0)).r;
			if (Stood > 0.0)
			{
				// Behind the face, but not so far that it only passes in front.
				const float Behind = (Point.z - 1.0 / Stood) / Radius;
				Most = max(Most, Share[Out] * saturate(Behind * 3.0) * saturate(3.0 - Behind));
			}
		}
		Sum += Most;
	}
	// Against a straight wall half of the ways are blocked: that is as dark as it gets.
	return saturate(Sum * (2.2 / float(AroundCount)));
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
		// Eased at both ends, and as dark at the foot as the ground beside it.
		return float4(smoothstep(0.0, 1.0, FootOf(Here)) * 0.9, 1.0, 0.0, 1.0);
	}
	// The ground: darkened about what stands on it.
	return float4(Around(Here), 1.0, 0.0, 1.0);
}
