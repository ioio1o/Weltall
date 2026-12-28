#pragma once

#include "Display/DisplayFrame.h"
#include "Kit/Gpu/GpuResource.h"
#include "Rendering/PicturePasses.h"
#include "Scene/ScenePasses.h"

#include <array>
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <vector>

namespace SdlKit
{
	class FGpuCommon;
	class FRenderPass;
}

namespace Weltall::Sdl
{
	class FPicturePasses;
	class FPictureRenderer;

	/**
	 * Draws 3D scenes (FFieldSceneDraw, FieldScene.hlsl), each into a picture of its own with its depth and its anti-aliasing,
	 * brought into the target after (SceneResolve.hlsl), or straight over what the target holds. For targets of one format.
	 */
	class FSceneRenderer
	{
	public:
		/** A scene ready to be drawn: its buffers and its pictures, which the scenes of later frames use again. */
		struct FReadyScene;

		/** How many samples a pixel an anti-aliased scene's targets of this format have on Device: ScenePasses::MsaaSamples, or 1. */
		static SDL_GPUSampleCount MultisampledCount(SDL_GPUDevice* Device, SDL_GPUTextureFormat TargetFormat);

		/** Null when its shaders cannot be made (SDL_GetError says why). The others must outlive it; Pictures has the same MultisampledCount. */
		static std::unique_ptr<FSceneRenderer> Create(SDL_GPUDevice* Device, SDL_GPUTextureFormat TargetFormat, const SdlKit::FGpuCommon& Common, FPictureRenderer& Pictures,
			const FPicturePasses& Passes);
		~FSceneRenderer();

		/** A new display frame: the scenes prepared for the last are let go. */
		void BeginFrame() { ReadyCount = 0; }

		/** Whether scenes brought from their pictures get the HD-2D look. */
		void SetHd2d(bool bOn, const FHd2dStrengths& Strengths)
		{
			bHd2d = bOn;
			Hd2dStrengths = Strengths;
		}

		/** Makes Scene ready to be drawn over Area of a target; its pictures' triangles go with those of the frame. Until the next BeginFrame. */
		const FReadyScene& Prepare(SDL_GPUCopyPass* Copy, const FDisplayScene& Scene, const FDisplayRect& Area);

		/** Draws a scene into its picture, unless it is drawn over its target. Outside any pass, once its copies are done. */
		void DrawPicture(SDL_GPUCommandBuffer* Commands, const FReadyScene& Ready);

		/** Brings the scene's picture into a target, or draws the scene over it. */
		void Draw(const SdlKit::FRenderPass& Pass, const FReadyScene& Ready);

	private:
		FSceneRenderer() = default;

		/** Sets up the sun's camera over a prepared scene and uploads what it draws with. */
		void PrepareShadow(SDL_GPUCopyPass* Copy, FReadyScene& Ready, const FDisplayRect& Area);
		/** Draws what casts shadows into the shadow map, outside any pass. */
		void DrawShadow(SDL_GPUCommandBuffer* Commands, const FReadyScene& Ready);
		/** A depth-only pass of the scene's own shaders over Order's runs, from the camera given by ProjectionScale. */
		void DrawDepth(SDL_GPUCommandBuffer* Commands, const FReadyScene& Ready, SDL_GPUTexture* Target, SDL_GPUBuffer* Order,
			SDL_GPUBuffer* Objects, FFloat2 ProjectionScale, std::span<const FFieldDrawRun> Runs);
		/** The runs [First, End) of a scene, whose own target is Area of the pass's. */
		void DrawRuns(const SdlKit::FRenderPass& Pass, const FReadyScene& Ready, const FDisplayRect& Area, const FDisplayRect& Scissor, int32 First, int32 End, bool bDepth);
		/** The pipeline of a draw's states, made the first time it is asked for; null when it cannot be. */
		SDL_GPUGraphicsPipeline* PipelineFor(const FSceneRunDraw& Draw, const FScenePixelShader& Pixels, bool bMultisampled, bool bDepth);
		/** A version of the pixel shader, made the first time it is asked for; null when it cannot be. */
		SDL_GPUShader* PixelShaderFor(const FScenePixelShader& Pixels, bool bMultisampled);

		SDL_GPUDevice* Device = nullptr;
		SDL_GPUTextureFormat Format = SDL_GPU_TEXTUREFORMAT_INVALID;
		SDL_GPUTextureFormat DepthFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
		SDL_GPUSampleCount Multisampled = SDL_GPU_SAMPLECOUNT_1;
		const SdlKit::FGpuCommon* Common = nullptr;
		FPictureRenderer* Pictures = nullptr;
		const FPicturePasses* Passes = nullptr;
		SdlKit::FGpuShader VertexShader;
		/** By FScenePixelShader's number, for one sample and then for several. */
		std::array<SdlKit::FGpuShader, 2 * FScenePixelShader::Count> PixelShaders;
		/** For the depth of polygons without a hole (FSceneRunDraw::bWhole), whatever the samples. */
		SdlKit::FGpuShader DepthPixelShader;
		std::unordered_map<uint64, SdlKit::FGpuPipeline> Pipelines;
		std::vector<std::unique_ptr<FReadyScene>> ReadyScenes;
		std::size_t ReadyCount = 0;
		bool bHd2d = false;
		FHd2dStrengths Hd2dStrengths;
		SdlKit::FGpuPipeline ShadowPipeline;
		/** Half the width the shadow map covered last. */
		float ShadowHalf = 0.0f;
	};
}
