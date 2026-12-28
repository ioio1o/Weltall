// The HD-2D look over a drawn scene as it is brought into the output, in one pass: depth of field, ambient occlusion,
// the sun and the shadows it casts, haze in the distance, light spilling from bright warm things, sun shafts, bloom from the bright pixels around, a grade and a vignette. Without the scene's
// depth the depth of field goes by the height on screen (sharp across the middle), and there is no shading or haze.
//
// The depth is the scene's: the near plane over the view depth, 0 where nothing is. With the camera's projection it
// gives back where each pixel lies in view space.

#include "SdlBindings.hlsli"
#include "SceneResolveRules.ush"

SDL_PIXEL_TEXTURE(float4, Scene, 0);
SDL_PIXEL_TEXTURE(float4, SceneDepth, 1);
SDL_PIXEL_TEXTURE(float4, GlowMap, 2);
// The scenery's depth as the sun's camera sees it.
SDL_PIXEL_TEXTURE(float4, ShadowMap, 3);
// The characters alone, at their true depths.
SDL_PIXEL_TEXTURE(float4, SpriteDepth, 4);
// The characters' shadows as they lie on the ground, seen from the camera.
SDL_PIXEL_TEXTURE(float4, GroundDepth, 5);
// Ambient occlusion, and where it was found (Hd2dOcclusion.hlsl).
SDL_PIXEL_TEXTURE(float4, OcclusionMap, 6);

cbuffer FHd2dParameters : register(b0, space3)
{
	// Where the area starts in the output, its size there, and how many scene pixels across each output pixel averages.
	int2 AreaOrigin;
	int2 AreaSize;
	int Factor;
	int HasDepth;
	// How much of each effect shows: 0 none, 1 the effect as designed.
	float DofStrength;
	float Shading;
	float Light;
	float HazeStrength;
	float Bloom;
	float Grade;
	float Vignette;
	float Shafts;
	float Lighting;
	float Shadows;
	// The scene's camera (FieldSceneRules.ush, its near plane 1) and the sun's, whose scale is 0 without a shadow map.
	float2 ProjectionScale;
	float LightScale;
	float Bias;
	float3 Sun;
	float HasSprites;
	float4 LightRows[3];
	// The depth in focus where the game knows it, else 0.
	float GivenFocus;
	float HasGround;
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

// The depth in focus where the game gives none: that of what stands around the middle of the picture, where the camera keeps the player.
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

// Where the pixel At of the scene lies in view space (x right, y down, z ahead).
float3 ViewAt(float2 At, float Depth)
{
	const float2 Ndc = At / float2(AreaSize * Factor) * float2(2.0, -2.0) + float2(-1.0, 1.0);
	const float Z = 1.0 / Depth;
	return float3(Ndc.x * Z / ProjectionScale.x, -Ndc.y * Z / ProjectionScale.y, Z);
}

// The share of the sun hidden from a point, averaged over six texels of the map each way for a soft edge.
float ShadowAt(float3 Point)
{
	const float4 P = float4(Point, 1.0);
	const float3 Light = float3(dot(LightRows[0], P), dot(LightRows[1], P), dot(LightRows[2], P));
	const float2 Uv = Light.xy * (LightScale / Light.z) * 0.5 + 0.5;
	if (any(Uv < 0.0) || any(Uv > 1.0))
	{
		return 0.0;
	}
	const float2 Texel = Uv * 1024.0 - 0.5;
	const int2 Base = int2(floor(Texel));
	const float2 Part = Texel - floor(Texel);
	const float Near = 1.0 / max(Light.z - Bias, 1.0);
	float Hidden = 0.0;
	[unroll] for (int Y = -2; Y <= 3; ++Y)
	{
		const float Down = Y == -2 ? 1.0 - Part.y : Y == 3 ? Part.y : 1.0;
		[unroll] for (int X = -2; X <= 3; ++X)
		{
			const float Across = X == -2 ? 1.0 - Part.x : X == 3 ? Part.x : 1.0;
			const int2 At = clamp(Base + int2(X, Y), int2(0, 0), int2(1023, 1023));
			Hidden += ShadowMap.Load(int3(At, 0)).r > Near ? Across * Down : 0.0;
		}
	}
	// Faded out at the map's edge, so that nothing pops in or out as the camera turns.
	const float2 Edge = min(Uv, 1.0 - Uv);
	return Hidden / 25.0 * saturate(min(Edge.x, Edge.y) * 16.0);
}

// How much of the painted floor's pixel At a character's shadow covers, its edge softened. A floor with no depth cannot
// be looked up in the shadow map.
float GroundShade(float2 At, float Unit)
{
	if (HasGround == 0.0)
	{
		return 0.0;
	}
	const int2 Last = AreaSize * Factor - int2(1, 1);
	static const float Weight[4] = {1.0, 2.0, 2.0, 1.0};
	float Sum = 0.0;
	[unroll] for (int Y = 0; Y < 4; ++Y)
	{
		[unroll] for (int X = 0; X < 4; ++X)
		{
			const float2 Tap = At + (float2(float(X), float(Y)) - 1.5) * (Unit * 1.2);
			Sum += GroundDepth.Load(int3(clamp(int2(Tap), int2(0, 0), Last), 0)).r > 0.0 ? Weight[X] * Weight[Y] : 0.0;
		}
	}
	return Sum / 36.0;
}

// The occlusion around the place Uv of the area: eight smooth reads in two rings, so that wall and ground run
// into each other without a line; characters' places left out.
float OcclusionAt(float2 Uv)
{
	uint Width, Height;
	OcclusionMap.GetDimensions(Width, Height);
	const float2 Texel = 1.0 / float2(float(Width), float(Height));
	float2 Sum = float2(0.0, 0.0);
	static const float2 Offsets[8] = {float2(-0.75, -0.75), float2(0.75, -0.75), float2(-0.75, 0.75), float2(0.75, 0.75),
		float2(-2.0, 0.0), float2(2.0, 0.0), float2(0.0, -2.0), float2(0.0, 2.0)};
	[unroll] for (int Index = 0; Index < 8; ++Index)
	{
		const float2 Offset = Offsets[Index];
		Sum += OcclusionMap.SampleLevel(OcclusionMapSampler, Uv + Offset * Texel, 0.0).rg;
	}
	return Sum.g > 0.001 ? Sum.r / Sum.g : 0.0;
}

// Whether the pixel At shows a character, and the depth it then truly has: the scene's stands at its ordering-table entry.
bool IsSprite(float2 At, inout float Depth)
{
	if (HasSprites == 0.0 || Depth <= 0.0)
	{
		return false;
	}
	const int2 Last = AreaSize * Factor - int2(1, 1);
	const float True = SpriteDepth.Load(int3(clamp(int2(At), int2(0, 0), Last), 0)).r;
	// Something well in front of the character covers it.
	if (True <= 0.0 || Depth > True * 1.25)
	{
		return false;
	}
	Depth = True;
	return true;
}

float4 MainPS(float4 Position : SV_Position) : SV_Target0
{
	const int2 Local = int2(Position.xy) - AreaOrigin;
	const float2 Uv = (float2(Local) + 0.5) / float2(AreaSize);
	const float2 Center = (float2(Local) + 0.5) * float(Factor);
	// One pixel of a 270-line picture, in scene pixels.
	const float Unit = float(AreaSize.y * Factor) / 270.0;
	float3 Color = AverageScenePixels(Scene, Local * Factor, Factor);

	// Read from the pixels alone, a painted floor without depth could leave no focus for a frame, and with it no shading.
	const float Focus = HasDepth == 0 ? 0.0 : GivenFocus > 0.0 ? GivenFocus : FocusDepth();
	float Depth = HasDepth != 0 ? DepthAt(Center) : 0.0;
	const bool bSprite = IsSprite(Center, Depth);
	// What has no depth (painted floors and backdrops) blurs by its height on screen.
	const float Soft = Focus > 0.0 && Depth > 0.0 ? smoothstep(0.08, 0.45, abs(1.0 - Depth / Focus)) : smoothstep(0.18, 0.48, abs(Uv.y - 0.55));
	if (Soft * DofStrength > 0.0)
	{
		const float Radius = Soft * DofStrength * Unit * 1.8;
		float3 Sum = Color;
		[unroll] for (int Index = 0; Index < TapCount; ++Index)
		{
			Sum += SceneAt(Center + Taps[Index] * Radius);
			Sum += SceneAt(Center + Taps[(Index + 1) % TapCount] * (Radius * 0.5));
		}
		Color = Sum / float(1 + 2 * TapCount);
	}

	// A painted floor has no surface to light: the shadow alone falls on it.
	if (Depth <= 0.0)
	{
		Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.50, 0.54, 0.70), saturate(Shadows * GroundShade(Center, Unit)));
	}

	if (Focus > 0.0 && Depth > 0.0)
	{
		const float2 Pixel = floor(Center) + 0.5;
		const float3 Here = ViewAt(Pixel, Depth);
		const float Sharp = 1.0 - 0.5 * saturate(Soft * DofStrength);
		const bool bSunny = dot(Sun, Sun) > 0.0;
		// No surface's tilt is guessed from the depth: along the ground's polygon edges the guess is wrong and draws them.
		// The point is lifted towards the sun, so that a surface casting on the map does not shade itself. The game shades a
		// character as a whole by what stands between it and the sun (FieldFrameGeometry.cpp).
		const float Hidden = LightScale > 0.0 && !bSprite ? ShadowAt(Here + Sun * (2.0 * Bias)) : 0.0;

		if (Lighting > 0.0 && bSunny)
		{
			const float Diffuse = 1.0 - Hidden;
			const float3 Lit = float3(0.82, 0.86, 0.97) + float3(0.40, 0.33, 0.20) * Diffuse;
			Color *= lerp(float3(1.0, 1.0, 1.0), Lit, Lighting * Sharp);
		}
		// Shadows are cooler than what the sun reaches.
		Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.50, 0.54, 0.70), saturate(Shadows * Hidden * Sharp));

		if (Shading > 0.0 && !bSprite)
		{
			// Tinted as the shadows are, not blackened.
			const float Occlusion = saturate(OcclusionAt(Uv) * (Shading * 0.65)) * (1.0 - Soft * DofStrength);
			Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.30, 0.33, 0.46), Occlusion);
		}
	}
	if (Focus > 0.0 && Depth > 0.0)
	{
		const float Haze = smoothstep(0.03, 0.4, 1.0 - Depth / Focus);
		Color = lerp(Color, float3(0.56, 0.63, 0.72), 0.4 * HazeStrength * Haze);
	}

	if (Light > 0.0)
	{
		// Fires and lamps light the dimmer surfaces around them (Hd2dGlow.hlsl gathered their light).
		const float Lit = dot(Color, float3(0.2126, 0.7152, 0.0722));
		Color *= 1.0 + GlowMap.SampleLevel(GlowMapSampler, Uv, 0.0).rgb * (2.5 * Light * (1.0 - smoothstep(0.25, 0.65, Lit)));
	}

	float3 Glow = float3(0.0, 0.0, 0.0);
	[unroll] for (int Index = 0; Index < TapCount; ++Index)
	{
		Glow += max(SceneAt(Center + Taps[Index] * (Unit * 2.5)) - 0.62, 0.0);
		Glow += max(SceneAt(Center + Taps[(Index + 1) % TapCount] * (Unit * 5.0)) - 0.62, 0.0);
	}
	// Screened on, so that sunlit ground does not burn out.
	Color = 1.0 - (1.0 - saturate(Color)) * (1.0 - saturate(Glow * (1.4 * Bloom / float(2 * TapCount))));

	// Contrast, a little more colour, cool shadows and warm lights.
	const float3 Plain = Color;
	Color = lerp(Color, Color * Color * (3.0 - 2.0 * Color), 0.3);
	const float Luma = dot(Color, float3(0.2126, 0.7152, 0.0722));
	Color = lerp(float3(Luma, Luma, Luma), Color, 1.12);
	Color *= lerp(float3(0.94, 0.97, 1.08), float3(1.06, 1.01, 0.93), Luma);

	Color = lerp(Plain, Color, Grade);

	// Beams slanting down from the upper left, over the scenery only.
	if (Shafts > 0.0 && (HasDepth == 0 || Depth > 0.0))
	{
		const float Across = Uv.x * float(AreaSize.x) / float(AreaSize.y) - 0.5 * Uv.y;
		const float Beam = saturate(sin(Across * 11.0) * 0.6 + sin(Across * 23.0 + 1.7) * 0.4);
		const float3 Ray = float3(1.0, 0.9, 0.65) * (0.22 * Shafts * Beam * saturate(1.0 - 1.1 * Uv.y));
		Color = 1.0 - (1.0 - saturate(Color)) * (1.0 - Ray);
	}

	// The middle is left alone and the darkness gathers towards the corners: 0 at the centre, 1 at an edge's middle.
	const float Out = length((Uv - 0.5) * 2.0);
	Color *= 1.0 - saturate(0.5 * Vignette * smoothstep(0.5, 1.4, Out));
	return float4(saturate(Color), 1.0);
}
