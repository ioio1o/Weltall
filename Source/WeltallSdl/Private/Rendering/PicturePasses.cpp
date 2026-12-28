#include "Rendering/PicturePasses.h"

#include "BattlingTrailsMainPS.h"
#include "FillMainPS.h"
#include "Hd2dGlowMainPS.h"
#include "Hd2dMainPS.h"
#include "Hd2dOcclusionMainPS.h"
#include "Kit/Gpu/FullscreenPipeline.h"
#include "Kit/Gpu/GpuCommon.h"
#include "Kit/Gpu/RenderPass.h"
#include "PictureStretchMainPS.h"
#include "Rendering/DisplayRects.h"
#include "SceneResolveMainPS.h"
#include "ScreenBlurMainPS.h"

namespace Weltall::Sdl
{
	namespace
	{
		/** SceneResolve.hlsl's uniforms, padded to the 16 bytes uniform buffers are counted in, as the others. */
		struct FCopyParameters
		{
			int32 AreaOrigin[2] = {};
			int32 Factor = 1;
			int32 Padding = 0;
		};

		/** Hd2d.hlsl's uniforms. */
		struct FHd2dParameters
		{
			int32 AreaOrigin[2] = {};
			int32 AreaSize[2] = {};
			int32 Factor = 1;
			int32 HasDepth = 0;
			FHd2dStrengths Strengths;
			FHd2dView View;
		};

		/** Hd2dGlow.hlsl's uniforms. */
		struct FGlowParameters
		{
			float SourceSize[2] = {};
			float TargetSize[2] = {};
			int32 HasDepth = 0;
			int32 Padding[3] = {};
		};

		/** Hd2dOcclusion.hlsl's uniforms. */
		struct FOcclusionParameters
		{
			float SourceSize[2] = {};
			float TargetSize[2] = {};
			float ProjectionScale[2] = {};
			int32 HasSprites = 0;
			int32 Padding = 0;
			float Up[3] = {};
			float UpPadding = 0.0f;
		};

		/** ScreenBlur.hlsl's uniforms. */
		struct FBlurParameters
		{
			float AreaUv[4] = {};
			float SourceSize[2] = {};
			float Step = 0.0f;
			float Padding = 0.0f;
		};

		SdlKit::FShaderBindings Bindings(uint32 Samplers, uint32 UniformBuffers)
		{
			SdlKit::FShaderBindings Made;
			Made.Samplers = Samplers;
			Made.UniformBuffers = UniformBuffers;
			return Made;
		}
	}

	std::unique_ptr<FPicturePasses> FPicturePasses::Create(SDL_GPUDevice* Device, SDL_GPUTextureFormat TargetFormat, const SdlKit::FGpuCommon& Common)
	{
		std::unique_ptr<FPicturePasses> Passes(new FPicturePasses());
		Passes->Common = &Common;
		Passes->CopyPipeline = SdlKit::MakeFullscreenPipeline(Device, {SceneResolveMainPSSpirv, SceneResolveMainPSMsl, "MainPS"}, Bindings(1, 1), TargetFormat);
		Passes->Hd2dPipeline = SdlKit::MakeFullscreenPipeline(Device, {Hd2dMainPSSpirv, Hd2dMainPSMsl, "MainPS"}, Bindings(7, 1), TargetFormat);
		Passes->GlowPipeline = SdlKit::MakeFullscreenPipeline(Device, {Hd2dGlowMainPSSpirv, Hd2dGlowMainPSMsl, "MainPS"}, Bindings(2, 1), TargetFormat);
		Passes->OcclusionPipeline = SdlKit::MakeFullscreenPipeline(Device, {Hd2dOcclusionMainPSSpirv, Hd2dOcclusionMainPSMsl, "MainPS"}, Bindings(3, 1), OcclusionFormat);
		Passes->StretchPipeline = SdlKit::MakeFullscreenPipeline(Device, {PictureStretchMainPSSpirv, PictureStretchMainPSMsl, "MainPS"}, Bindings(1, 1), TargetFormat);
		Passes->FillPipeline = SdlKit::MakeFullscreenPipeline(Device, {FillMainPSSpirv, FillMainPSMsl, "MainPS"}, Bindings(0, 1), TargetFormat);
		Passes->BlurPipeline = SdlKit::MakeFullscreenPipeline(Device, {ScreenBlurMainPSSpirv, ScreenBlurMainPSMsl, "MainPS"}, Bindings(1, 1), TargetFormat);
		Passes->DimPipeline = SdlKit::MakeFullscreenPipeline(Device, {BattlingTrailsMainPSSpirv, BattlingTrailsMainPSMsl, "MainPS"}, Bindings(1, 0), TargetFormat);
		return Passes->CopyPipeline && Passes->Hd2dPipeline && Passes->GlowPipeline && Passes->OcclusionPipeline && Passes->StretchPipeline && Passes->FillPipeline && Passes->BlurPipeline && Passes->DimPipeline ? std::move(Passes) : nullptr;
	}

	void FPicturePasses::Copy(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area, int32 OriginX, int32 OriginY, int32 Factor) const
	{
		if (Source == nullptr || !Pass.SetArea(ToSdl(Area)))
		{
			return;
		}
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), CopyPipeline.Get());
		const SDL_GPUTextureSamplerBinding Texture = Common->ReadNearest(Source);
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, &Texture, 1);
		const FCopyParameters Parameters{{OriginX, OriginY}, Factor};
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, &Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Hd2d(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, SDL_GPUTexture* Depth, SDL_GPUTexture* Glow, SDL_GPUTexture* Occlusion, SDL_GPUTexture* ShadowMap, SDL_GPUTexture* Sprites,
		SDL_GPUTexture* Ground,
		const FDisplayRect& Area,
		int32 Factor, const FHd2dStrengths& Strengths, const FHd2dView& View) const
	{
		if (Source == nullptr || !Pass.SetArea(ToSdl(Area)))
		{
			return;
		}
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), Hd2dPipeline.Get());
		// Every slot is bound, whether or not there is a depth or a glow to read.
		const SDL_GPUTextureSamplerBinding Textures[7] = {Common->ReadNearest(Source), Common->ReadNearest(Depth != nullptr ? Depth : Source),
			Common->ReadLinear(Glow != nullptr ? Glow : Source), Common->ReadNearest(ShadowMap != nullptr ? ShadowMap : Source),
			Common->ReadNearest(Sprites != nullptr ? Sprites : Source), Common->ReadNearest(Ground != nullptr ? Ground : Source),
			Common->ReadLinear(Occlusion != nullptr ? Occlusion : Source)};
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, Textures, 7);
		FHd2dParameters Parameters{{Area.X, Area.Y}, {Area.Width, Area.Height}, Factor, Depth != nullptr ? 1 : 0, Strengths, View};
		if (ShadowMap == nullptr)
		{
			Parameters.View.LightScale = 0.0f;
		}
		Parameters.View.HasSprites = Sprites != nullptr ? 1.0f : 0.0f;
		Parameters.View.HasGround = Ground != nullptr ? 1.0f : 0.0f;
		if (Glow == nullptr)
		{
			Parameters.Strengths.Light = 0.0f;
		}
		if (Occlusion == nullptr)
		{
			Parameters.Strengths.Shading = 0.0f;
		}
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, &Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Hd2dGlow(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, SDL_GPUTexture* Depth, int32 Width, int32 Height) const
	{
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), GlowPipeline.Get());
		const SDL_GPUTextureSamplerBinding Textures[2] = {Common->ReadNearest(Source), Common->ReadNearest(Depth != nullptr ? Depth : Source)};
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, Textures, 2);
		const FGlowParameters Parameters{{static_cast<float>(Width), static_cast<float>(Height)},
			{static_cast<float>(Pass.Width()), static_cast<float>(Pass.Height())}, Depth != nullptr ? 1 : 0};
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, &Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Hd2dOcclusion(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Depth, SDL_GPUTexture* Occluders, SDL_GPUTexture* Sprites,
		int32 Width, int32 Height, const FHd2dView& View, const FFloat3& Up) const
	{
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), OcclusionPipeline.Get());
		const SDL_GPUTextureSamplerBinding Textures[3] = {Common->ReadNearest(Depth), Common->ReadNearest(Occluders),
			Common->ReadNearest(Sprites != nullptr ? Sprites : Depth)};
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, Textures, 3);
		const FOcclusionParameters Parameters{{static_cast<float>(Width), static_cast<float>(Height)},
			{static_cast<float>(Pass.Width()), static_cast<float>(Pass.Height())}, {View.ProjectionScale[0], View.ProjectionScale[1]}, Sprites != nullptr ? 1 : 0, 0,
			{Up.X, Up.Y, Up.Z}};
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, &Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Stretch(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area) const
	{
		if (Source == nullptr || !Pass.SetArea(ToSdl(Area)))
		{
			return;
		}
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), StretchPipeline.Get());
		const SDL_GPUTextureSamplerBinding Texture = Common->ReadNearest(Source);
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, &Texture, 1);
		const float Parameters[4] = {static_cast<float>(Area.X), static_cast<float>(Area.Y), static_cast<float>(Area.Width), static_cast<float>(Area.Height)};
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Fill(const SdlKit::FRenderPass& Pass, const FDisplayRect& Area, const FFloat3& Color) const
	{
		if (!Pass.SetArea(ToSdl(Area)))
		{
			return;
		}
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), FillPipeline.Get());
		const float Parameters[4] = {Color.X, Color.Y, Color.Z, 1.0f};
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Blur(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area, float Step) const
	{
		if (Source == nullptr || !Pass.SetArea(ToSdl(Area)))
		{
			return;
		}
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), BlurPipeline.Get());
		const SDL_GPUTextureSamplerBinding Texture = Common->ReadLinear(Source);
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, &Texture, 1);
		const float Width = static_cast<float>(Pass.Width());
		const float Height = static_cast<float>(Pass.Height());
		const FBlurParameters Parameters{{(static_cast<float>(Area.X) + 0.5f) / Width, (static_cast<float>(Area.Y) + 0.5f) / Height,
			(static_cast<float>(Area.X + Area.Width) - 0.5f) / Width, (static_cast<float>(Area.Y + Area.Height) - 0.5f) / Height}, {Width, Height}, Step};
		SDL_PushGPUFragmentUniformData(Pass.Commands(), 0, &Parameters, sizeof(Parameters));
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}

	void FPicturePasses::Dim(const SdlKit::FRenderPass& Pass, SDL_GPUTexture* Source, const FDisplayRect& Area) const
	{
		if (Source == nullptr || !Pass.SetArea(ToSdl(Area)))
		{
			return;
		}
		SDL_BindGPUGraphicsPipeline(Pass.Handle(), DimPipeline.Get());
		const SDL_GPUTextureSamplerBinding Texture = Common->ReadNearest(Source);
		SDL_BindGPUFragmentSamplers(Pass.Handle(), 0, &Texture, 1);
		SDL_DrawGPUPrimitives(Pass.Handle(), 3, 1, 0, 0);
	}
}
