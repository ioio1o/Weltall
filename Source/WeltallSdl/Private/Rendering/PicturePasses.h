#pragma once

#include "Kit/Gpu/GpuResource.h"
#include "Graphics/FloatVectors.h"
#include "Presentation/ScreenLayout.h"

#include <memory>

namespace SdlKit
{
	class FGpuCommon;
	class FRenderPass;
}

namespace Weltall::Sdl
{

	/** How much of each HD-2D effect shows, 0 none, 1 the effect as designed; in Hd2d.hlsl's uniforms' order. */
	struct FHd2dStrengths
	{
		float DepthOfField = 0.0f;
		float Shading = 0.0f;
		float Light = 0.0f;
		float Haze = 0.0f;
		float Bloom = 0.0f;
		float Grade = 0.0f;
		float Vignette = 0.0f;
		float Shafts = 0.0f;
		float Lighting = 0.0f;
		float Shadows = 0.0f;
	};

	/** What HD-2D needs to place a pixel of a scene in view space and to see whether the sun reaches it; in Hd2d.hlsl's order. */
	struct FHd2dView
	{
		float ProjectionScale[2] = {1.0f, 1.0f};
		/** The sun's camera's projection scale, 0 where there is no shadow map. */
		float LightScale = 0.0f;
		float Bias = 0.0f;
		/** xyz towards the sun; HasSprites follows it. */
		float Sun[3] = {};
		float HasSprites = 0.0f;
		/** View space to the sun camera's, the translation in w. */
		float LightRows[3][4] = {};
		/** The depth in focus as the depth buffer holds depths, 0 where the pixels must say. */
		float FocusDepth = 0.0f;
		float HasGround = 0.0f;
		float Padding[2] = {};
	};

	/** What is drawn over a rectangle of a target of one format, pixel by pixel: pictures already drawn, and colours. */
	class FPicturePasses
	{
	public:
		/** The format of what Hd2dOcclusion draws into: the occlusion, and where it was found. */
		static constexpr SDL_GPUTextureFormat OcclusionFormat = SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;

		/** Null when its shaders or pipelines cannot be made (SDL_GetError says why). Common must outlive it. */
		static std::unique_ptr<FPicturePasses> Create(SDL_GPUDevice* Device, SDL_GPUTextureFormat TargetFormat, const SdlKit::FGpuCommon& Common);

		/** Source, whose first pixel lies at (OriginX, OriginY) of the target, each pixel the mean of Factor x Factor of its own. */
		void Copy(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area, int32 OriginX, int32 OriginY, int32 Factor = 1) const;

		/** Copy, with the HD-2D look (Hd2d.hlsl). Depth is Source's, or null where it cannot be read; Glow, what Hd2dGlow made of Source, or null; Occlusion, what Hd2dOcclusion made, or null. */
		void Hd2d(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, SDL_GPUTexture* Depth, SDL_GPUTexture* Glow, SDL_GPUTexture* Occlusion, SDL_GPUTexture* ShadowMap, SDL_GPUTexture* Sprites,
			SDL_GPUTexture* Ground,
			const FDisplayRect& Area,
			int32 Factor, const FHd2dStrengths& Strengths, const FHd2dView& View) const;

		/** The light the bright warm parts of Source (Width x Height) cast around them, over the whole of a small target (Hd2dGlow.hlsl). */
		void Hd2dGlow(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, SDL_GPUTexture* Depth, int32 Width, int32 Height) const;

		/**
		 * The ambient occlusion of a scene of Width x Height, over the whole of a smaller target (Hd2dOcclusion.hlsl). Occluders
		 * is the depth of what occludes, the target's size; Up the floor's up in view space. Sprites may be null.
		 */
		void Hd2dOcclusion(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Depth, SDL_GPUTexture* Occluders, SDL_GPUTexture* Sprites,
			int32 Width, int32 Height, const FHd2dView& View, const FFloat3& Up) const;

		/** The whole of Source stretched over Area, each pixel the nearest of its own (PictureStretch.hlsl). */
		void Stretch(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area) const;

		void Fill(const SdlKit::FRenderPass& Pass, const FDisplayRect& Area, const FFloat3& Color) const;

		/** Source, a picture of the target's size, blurred within Area as the console's 2 x 2 means of pixels Step across do (ScreenBlur.hlsl). */
		void Blur(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area, float Step) const;

		/** Source, a picture of the target's size, dimmed over what is there, as the arena's demonstration copies its frame before (BattlingTrails.hlsl). */
		void Dim(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area) const;

	private:
		FPicturePasses() = default;

		const SdlKit::FGpuCommon* Common = nullptr;
		SdlKit::FGpuPipeline CopyPipeline;
		SdlKit::FGpuPipeline Hd2dPipeline;
		SdlKit::FGpuPipeline GlowPipeline;
		SdlKit::FGpuPipeline OcclusionPipeline;
		SdlKit::FGpuPipeline StretchPipeline;
		SdlKit::FGpuPipeline FillPipeline;
		SdlKit::FGpuPipeline BlurPipeline;
		SdlKit::FGpuPipeline DimPipeline;
	};
}
