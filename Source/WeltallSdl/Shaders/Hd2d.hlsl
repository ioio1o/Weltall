// The HD-2D look over a drawn scene as it is brought into the output, in one pass: depth of field, shading in creases and
// where things meet, haze in the distance, light spilling from bright warm things, bloom from the bright pixels around, a grade and a vignette. Without the scene's
// depth the depth of field goes by the height on screen (sharp across the middle), and there is no shading or haze.
//
// The depth is the scene's: the near plane over the view depth, 0 where nothing is. It is linear across a flat surface on
// screen, so a pixel farther than the mean of two opposite neighbours lies in a crease.

#include "SdlBindings.hlsli"
#include "SceneResolveRules.ush"

SDL_PIXEL_TEXTURE(float4, Scene, 0);
SDL_PIXEL_TEXTURE(float4, SceneDepth, 1);

cbuffer FHd2dParameters : register(b0, space3)
{
	// Where the area starts in the output, its size there, and how many scene pixels across each output pixel averages.
	int2 AreaOrigin;
	int2 AreaSize;
	int Factor;
	int HasDepth;
	// The strengths of the contact shading and of the light spill; 0 is off.
	float Shading;
	float Light;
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

float DepthAt(float2 At)
{
	const int2 Last = AreaSize * Factor - int2(1, 1);
	return SceneDepth.Load(int3(clamp(int2(At), int2(0, 0), Last), 0)).r;
}

// The depth in focus: that of what stands around the middle of the picture, where the camera keeps the player.
float FocusDepth()
{
	const float2 Size = float2(AreaSize * Factor);
	float Sum = 0.0;
	float Count = 0.0;
	[unroll] for (int Y = -1; Y <= 1; ++Y)
	{
		[unroll] for (int X = -1; X <= 1; ++X)
		{
			const float Depth = DepthAt(Size * (float2(0.5, 0.55) + float2(float(X), float(Y)) * 0.07));
			Sum += Depth;
			Count += Depth > 0.0 ? 1.0 : 0.0;
		}
	}
	return Count > 0.0 ? Sum / Count : 0.0;
}

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const int2 Local = int2(Position.xy) - AreaOrigin;
	const float2 Uv = (float2(Local) + 0.5) / float2(AreaSize);
	const float2 Center = (float2(Local) + 0.5) * float(Factor);
	// One pixel of a 270-line picture, in scene pixels.
	const float Unit = float(AreaSize.y * Factor) / 270.0;
	float3 Color = AverageScenePixels(Scene, Local * Factor, Factor);

	const float Focus = HasDepth != 0 ? FocusDepth() : 0.0;
	const float Depth = HasDepth != 0 ? DepthAt(Center) : 0.0;
	const float Soft = Focus > 0.0 ? smoothstep(0.08, 0.45, abs(1.0 - Depth / Focus)) : smoothstep(0.18, 0.48, abs(Uv.y - 0.55));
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

	if (Focus > 0.0 && Depth > 0.0)
	{
		// Creases and contacts: small differences only, so that no halo rings what stands apart.
		float Occlusion = 0.0;
		[unroll] for (int Index = 0; Index < TapCount / 2; ++Index)
		{
			const float2 Offset = Taps[Index] * (Unit * 2.5);
			const float Crease = ((DepthAt(Center + Offset) + DepthAt(Center - Offset)) * 0.5 - Depth) / Depth;
			Occlusion += smoothstep(0.004, 0.03, Crease) * (1.0 - smoothstep(0.05, 0.1, Crease));
		}
		Color *= 1.0 - Shading * (1.0 - Soft) * saturate(Occlusion / 2.0);

		const float Haze = smoothstep(0.12, 0.65, 1.0 - Depth / Focus);
		Color = lerp(Color, float3(0.10, 0.12, 0.17), 0.35 * Haze);
	}

	if (Light > 0.0)
	{
		// Fires and lamps light the dimmer surfaces around them that are about as far away. The taps spiral out, turned
		// differently at each pixel so that a small flame leaves no copies of itself.
		const float Turn = 6.2831853 * frac(52.9829189 * frac(dot(Position.xy, float2(0.06711056, 0.00583715))));
		float3 Spill = float3(0.0, 0.0, 0.0);
		[unroll] for (int Index = 0; Index < 16; ++Index)
		{
			const float Angle = Turn + 2.39996 * float(Index);
			const float2 At = Center + float2(cos(Angle), sin(Angle)) * (Unit * 22.0 * sqrt((float(Index) + 0.5) / 16.0));
			const float3 From = SceneAt(At);
			const float Warm = smoothstep(0.65, 0.95, From.r) * smoothstep(0.1, 0.4, From.r - From.b);
			const float Level = Focus > 0.0 && Depth > 0.0 ? 1.0 - smoothstep(0.1, 0.35, abs(DepthAt(At) / Depth - 1.0)) : 1.0;
			Spill += From * (Warm * Level);
		}
		const float Lit = dot(Color, float3(0.2126, 0.7152, 0.0722));
		Color *= 1.0 + Spill * (Light / 16.0 * (1.0 - smoothstep(0.25, 0.65, Lit)));
	}

	float3 Glow = float3(0.0, 0.0, 0.0);
	[unroll] for (int Index = 0; Index < TapCount; ++Index)
	{
		Glow += max(SceneAt(Center + Taps[Index] * (Unit * 2.5)) - 0.62, 0.0);
		Glow += max(SceneAt(Center + Taps[(Index + 1) % TapCount] * (Unit * 5.0)) - 0.62, 0.0);
	}
	// Screened on, so that sunlit ground does not burn out.
	Color = 1.0 - (1.0 - saturate(Color)) * (1.0 - saturate(Glow * (1.4 / float(2 * TapCount))));

	// Contrast, a little more colour, cool shadows and warm lights.
	Color = lerp(Color, Color * Color * (3.0 - 2.0 * Color), 0.3);
	const float Luma = dot(Color, float3(0.2126, 0.7152, 0.0722));
	Color = lerp(float3(Luma, Luma, Luma), Color, 1.12);
	Color *= lerp(float3(0.94, 0.97, 1.08), float3(1.06, 1.01, 0.93), Luma);

	const float2 Out = Uv - 0.5;
	Color *= 1.0 - 0.55 * dot(Out, Out);
	return float4(saturate(Color), 1.0);
}
