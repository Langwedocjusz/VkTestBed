#pragma once

#include "DeletionQueue.h"
#include "Image.h"
#include "Pipeline.h"

class PostProcessor {
  public:
    PostProcessor(VulkanContext &ctx, ShaderManager &manager, VkDescriptorPool staticPool);

    void OnImGui();

    void RebuildPipelines();

    // Render target should be in SHADER_READ_ONLY_OPTIMAL layout before calling this:
    void RecreateSwapchainResources(Image &renderTarget, VkImageView renderTargetView);

    // Render target should be in SHADER_READ_ONLY_OPTIMAL layout before calling this:
    void RunPostProcessPass(VkCommandBuffer cmd);

    Image &GetTargetImage()
    {
        return mFinalTarget->Img;
    }

  private:
    VulkanContext &mCtx;
    ShaderManager &mShaderManager;

    // Using UNORM, since vulkan spec does not guarantee presence
    // of SRGB format for transfer_src | storage image usage.
    // And my driver in fact did not support it :)
    static constexpr VkFormat FinalFormat = VK_FORMAT_R8G8B8A8_UNORM;
    std::optional<Texture>    mFinalTarget;

    bool  mBloomEnabled         = true;
    float mBloomStrength        = 0.1f;
    float mBloomResolutionScale = 1.0f;

    // TODO: This should be scaled along with screen resolution
    // to make the effect consistent:
    const uint32_t mBloomNumMips = 5;

    ComputePipeline mBloomDownscalePipeline;
    ComputePipeline mBloomUpscalePipeline;
    ComputePipeline mFinalPipeline;

    VkSampler                mBloomSampler;
    std::optional<Texture>   mBloomTarget;
    std::vector<VkImageView> mBloomSingleMipViews;

    DeletionQueue mSwapchainDeletionQueue;
    DeletionQueue mMainDeletionQueue;
};
