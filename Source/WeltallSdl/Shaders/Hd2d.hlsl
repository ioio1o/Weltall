// The HD-2D look over a drawn scene as it is brought into the output, in one pass: a tilt-shift depth of field (sharp across
// the middle, soft towards the top and bottom), bloom from the bright pixels around, a grade and a vignette.

#include "SdlBindings.hlsli"
#include "SceneResolveRules.ush"

SDL_PIXEL_TEXTURE(float4, Scene, 0);

cbuffer FHd2dParameters : register(b0, space3)
{
	// Where the area starts in the output, its size there, and how many scene pixels across each output pixel averages.
	int2 AreaOrigin;
	int2 AreaSize;
	int Factor;
};

static const int TapCount = 8;
static const float2 Taps[TapCount] = {
	float2(1.0, 0.0), float2(0.707, 0.707), float2(0.0, 1.0), float2(-0.707, 0.707),
	float2(-1.0, 0.0), float2(-0.707, -0.707), float2(0.0, -1.0), float2(0.707, -0.707)};

float3 SceneAt(float2 At)
{
	const int2 Last = AreaSize * Factor - int2(1, 1);
	return Scene.Load(int3(clamp(int2(At), int2(0, 0), Last), 0)).rgb;
}

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const int2 Local = int2(Position.xy) - AreaOrigin;
	const float2 Uv = (float2(Local) + 0.5) / float2(AreaSize);
	const float2 Center = (float2(Local) + 0.5) * float(Factor);
	// One pixel of a 270-line picture, in scene pixels.
	const float Unit = float(AreaSize.y * Factor) / 270.0;
	float3 Color = AverageScenePixels(Scene, Local * Factor, Factor);

	const float Soft = smoothstep(0.18, 0.48, abs(Uv.y - 0.55));
	if (Soft > 0.0)
	{
		const float Radius = Soft * Unit * 1.8;
		float3 Sum = Color;
		[unroll] for (int Index = 0; Index < TapCount; ++Index)
		{
			Sum += SceneAt(Center + Taps[Index] * Radius);
			Sum += SceneAt(Center + Taps[(Index + 1) % TapCount] * (Radius * 0.5));
		}
		Color = Sum / float(1 + 2 * TapCount);
	}

	float3 Glow = float3(0.0, 0.0, 0.0);
	[unroll] for (int Index = 0; Index < TapCount; ++Index)
	{
		Glow += max(SceneAt(Center + Taps[Index] * (Unit * 2.5)) - 0.62, 0.0);
		Glow += max(SceneAt(Center + Taps[(Index + 1) % TapCount] * (Unit * 5.0)) - 0.62, 0.0);
	}
	Color += Glow * (1.4 / float(2 * TapCount));

	// Contrast, a little more colour, cool shadows and warm lights.
	Color = saturate(Color);
	Color = lerp(Color, Color * Color * (3.0 - 2.0 * Color), 0.3);
	const float Luma = dot(Color, float3(0.2126, 0.7152, 0.0722));
	Color = lerp(float3(Luma, Luma, Luma), Color, 1.12);
	Color *= lerp(float3(0.94, 0.97, 1.08), float3(1.06, 1.01, 0.93), Luma);

	const float2 Out = Uv - 0.5;
	Color *= 1.0 - 0.55 * dot(Out, Out);
	return float4(saturate(Color), 1.0);
}
