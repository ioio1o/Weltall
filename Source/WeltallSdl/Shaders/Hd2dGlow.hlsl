// HD-2D's light spill, gathered into a small picture that Hd2d.hlsl reads smoothly: at each of its pixels, how much bright warm
// light (fires, lamps) stands around that place of the scene, the nearer the more. With the scene's depth, only lights about as far away as the place count.

#include "SdlBindings.hlsli"

SDL_PIXEL_TEXTURE(float4, Scene, 0);
SDL_PIXEL_TEXTURE(float4, SceneDepth, 1);

cbuffer FHd2dGlowParameters : register(b0, space3)
{
	float2 SourceSize;
	float2 TargetSize;
	int HasDepth;
};

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const float2 Center = Position.xy / TargetSize * SourceSize;
	// 22 pixels of a 270-line picture, in scene pixels.
	const float Radius = SourceSize.y / 270.0 * 22.0;
	const int2 Last = int2(SourceSize) - int2(1, 1);
	const float Here = HasDepth != 0 ? SceneDepth.Load(int3(clamp(int2(Center), int2(0, 0), Last), 0)).r : 0.0;
	float3 Sum = float3(0.0, 0.0, 0.0);
	float Weights = 0.0;
	[unroll] for (int Y = -4; Y <= 4; ++Y)
	{
		[unroll] for (int X = -4; X <= 4; ++X)
		{
			const float2 Offset = float2(float(X), float(Y)) / 4.5;
			const float Near = saturate(1.0 - dot(Offset, Offset));
			const float Weight = Near * Near;
			const int3 At = int3(clamp(int2(Center + Offset * Radius), int2(0, 0), Last), 0);
			const float3 From = Scene.Load(At).rgb;
			const float Level = Here > 0.0 ? 1.0 - smoothstep(0.1, 0.35, abs(SceneDepth.Load(At).r / Here - 1.0)) : 1.0;
			Sum += From * (Level * Weight * smoothstep(0.65, 0.95, From.r) * smoothstep(0.1, 0.4, From.r - From.b));
			Weights += Weight;
		}
	}
	return float4(Sum / Weights, 1.0);
}
