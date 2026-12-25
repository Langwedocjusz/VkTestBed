#include "PostProcessor.h"
#include "Pch.h"

#include "Barrier.h"
#include "Descriptor.h"
#include "Sampler.h"
#include "VkEnums.h"
#include "VkUtils.h"

#include "imgui.h"

PostProcessor::PostProcessor(VulkanContext &ctx, ShaderManager &manager, VkDescriptorPool staticPool)
    : mCtx(ctx)
    , mShaderManager(manager)
    , mBloomDownscalePipeline(ctx)
    , mBloomUpscalePipeline(ctx)
    , mFinalPipeline(ctx)
    , mSwapchainDeletionQueue(ctx)
    , mMainDeletionQueue(ctx)
{
    // Setup sampler state (linear, clamp to edge):
    // clang-format off
    mBloomSampler = 
        SamplerBuilder("PostfxBloomSampler")
            .SetMagFilter(VK_FILTER_LINEAR)
            .SetMinFilter(VK_FILTER_LINEAR)
            .SetAddressMode(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE)
            .SetMipmapMode(VK_SAMPLER_MIPMAP_MODE_LINEAR)
            .SetMaxLod(12.0f)
            .Build(mCtx, mMainDeletionQueue);
    // clang-format on

    // Build the pipelines:
    RebuildPipelines();

    // Allocate descriptor sets:
    mBloomDownscalePipeline.AllocateReflectedSets(ctx, staticPool);
    mBloomUpscalePipeline.AllocateReflectedSets(ctx, staticPool);
    mFinalPipeline.AllocateReflectedSets(ctx, staticPool);
}

void PostProcessor::OnImGui()
{
    ImGui::Checkbox("Bloom Enabled", &mBloomEnabled);
    ImGui::SliderFloat("Bloom Strength", &mBloomStrength, 0.0f, 1.0f);
    ImGui::SliderFloat("Bloom Resolution", &mBloomResolutionScale, 0.25f, 1.0f);
}

void PostProcessor::RebuildPipelines()
{
    // clang-format off
    mBloomDownscalePipeline.Rebuild(mShaderManager, {
        .DebugName = "PostfxBloomDownsample",
        .Source    = ShaderSource{"postfx/BloomDownsample.comp", {}},
    });

    mBloomUpscalePipeline.Rebuild(mShaderManager, {
        .DebugName = "PostfxBloomUpsample",
        .Source    = ShaderSource{"postfx/BloomUpsample.comp", {}},
    });

    mFinalPipeline.Rebuild(mShaderManager, {
        .DebugName = "PostxFinal",
        .Source    = ShaderSource{"postfx/Final.comp", {}},
    });
    // clang-format on
}

void PostProcessor::RecreateSwapchainResources(Image &renderTarget, VkImageView renderTargetView)
{
    mSwapchainDeletionQueue.flush();

    // Create bloom and final render targets:
    {
        using namespace vkenum::image_usage;

        const auto srcExtent = renderTarget.Info.extent;

        auto ScaleResolution = [this](uint32_t res) {
            return static_cast<uint32_t>(mBloomResolutionScale * static_cast<float>(res));
        };

        const VkExtent2D bloomExtent{
            .width  = ScaleResolution(srcExtent.width),
            .height = ScaleResolution(srcExtent.height),
        };

        const VkExtent2D finalExtent{
            .width  = srcExtent.width,
            .height = srcExtent.height,
        };

        // clang-format off
        mBloomTarget = Texture::Make2D(mCtx, {
            .Name      = "BloomTarget",
            .Extent    = bloomExtent,
            .Format    = renderTarget.Info.format,
            .Usage     = Storage | Sampled,
            .MipLevels = mBloomNumMips,
            .Layout    = VK_IMAGE_LAYOUT_GENERAL,
        });
        
        mFinalTarget = Texture::Make2D(mCtx, {
            .Name      = "FinalTarget",
            .Extent    = finalExtent,
            .Format    = FinalFormat,
            .Usage     = Storage | TransferSrc,
            .MipLevels = 1,
            .Layout    = VK_IMAGE_LAYOUT_GENERAL,
        });
        // clang-format on
    }

    // Create single mip-level views for the bloom target:
    mBloomSingleMipViews = mBloomTarget->Img.MakeViewsSingleMip();

    for (auto view : mBloomSingleMipViews)
    {
        mSwapchainDeletionQueue.push_back(view);
    }

    // Update the descriptor sets:
    using namespace Descriptor::Write;

    // clang-format off
    Descriptor::Update(mCtx, mBloomDownscalePipeline.DescriptorSets.at(0), {
        {.Binding = 0, .Data = StorageImages(mBloomSingleMipViews)},
        {.Binding = 1, .Data = CombinedSamplers(mBloomSingleMipViews, mBloomSampler, VK_IMAGE_LAYOUT_GENERAL)},
        {.Binding = 2, .Data = CombinedSamplers(renderTargetView, mBloomSampler)},
    });

    Descriptor::Update(mCtx, mBloomUpscalePipeline.DescriptorSets.at(0), {
        {.Binding = 0, .Data = StorageImages(mBloomSingleMipViews)},
        {.Binding = 1, .Data = CombinedSamplers(mBloomSingleMipViews, mBloomSampler, VK_IMAGE_LAYOUT_GENERAL)},
        {.Binding = 2, .Data = CombinedSamplers(renderTargetView, mBloomSampler)},
    });
    // clang-format on

    mCtx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) {
        using namespace vkenum::image_layout;

        barrier::ImageLayoutCoarse(cmd, {.Img = mBloomTarget->Img, .Old = General, .New = ShaderRead});
    });

    // clang-format off
    Descriptor::Update(mCtx, mFinalPipeline.DescriptorSets.at(0), {
        {.Binding = 0, .Data = StorageImages(mFinalTarget->View)},
        {.Binding = 1, .Data = CombinedSamplers(renderTargetView, mBloomSampler)},
        {.Binding = 2, .Data = CombinedSamplers(mBloomSingleMipViews[0], mBloomSampler)},
    });
    // clang-format on

    // Transition final target to correct layout:
    mCtx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) {
        using namespace vkenum::image_layout;

        barrier::ImageLayoutCoarse(cmd, {.Img = mFinalTarget->Img, .Old = General, .New = TransferSrc});
    });
}

void PostProcessor::RunPostProcessPass(VkCommandBuffer cmd)
{
    if (mBloomEnabled)
    {
        std::vector<glm::uvec2> resolutions;
        {
            resolutions.resize(mBloomNumMips);

            uint32_t resX = mBloomTarget->Img.Info.extent.width;
            uint32_t resY = mBloomTarget->Img.Info.extent.height;

            for (size_t mip = 0; mip < mBloomNumMips; mip++)
            {
                resolutions[mip] = glm::uvec2(resX, resY);

                // Update next mip resolution:
                resX = std::max(1u, resX / 2);
                resY = std::max(1u, resY / 2);
            }
        }

        barrier::TextureCompToGeneral(cmd, mBloomTarget->Img);

        // Downsampling passes:
        mBloomDownscalePipeline.Bind(cmd);
        mBloomDownscalePipeline.BindReflectedSets(cmd);

        for (uint32_t mip = 0; mip < mBloomNumMips; mip++)
        {
            if (mip > 0)
            {
                auto srcRange         = mBloomTarget->Img.GetDefaultRange();
                srcRange.baseMipLevel = mip - 1;
                srcRange.levelCount   = 1;

                barrier::TextureGeneralToGeneral(cmd, mBloomTarget->Img, srcRange);
            }

            struct PCData {
                uint32_t CurrentMip;
            };

            // clang-format off
            mBloomDownscalePipeline.PushConstants(cmd, PCData{
                .CurrentMip = static_cast<uint32_t>(mip),
            });
            // clang-format on

            auto res = resolutions[mip];
            mBloomDownscalePipeline.Dispatch(cmd, res.x, res.y);
        }

        // Upsample passes:
        mBloomUpscalePipeline.Bind(cmd);
        mBloomUpscalePipeline.BindReflectedSets(cmd);

        for (uint32_t mip = mBloomNumMips - 2; mip != uint32_t(-1); mip--)
        {
            auto srcRange         = mBloomTarget->Img.GetDefaultRange();
            srcRange.baseMipLevel = mip + 1;
            srcRange.levelCount   = 1;

            barrier::TextureGeneralToGeneral(cmd, mBloomTarget->Img, srcRange);

            struct PCData {
                uint32_t CurrentMip;
            };

            // clang-format off
            mBloomUpscalePipeline.PushConstants(cmd, PCData{
                .CurrentMip = static_cast<uint32_t>(mip),
            });
            // clang-format on

            auto res = resolutions[mip];
            mBloomUpscalePipeline.Dispatch(cmd, res.x, res.y);
        }

        barrier::TextureCompToSample(cmd, mBloomTarget->Img);
    }

    // Final composition pass:
    {
        barrier::TransferSrcToGeneral(cmd, mFinalTarget->Img);

        mFinalPipeline.Bind(cmd);
        mFinalPipeline.BindReflectedSets(cmd);

        struct PCData {
            int32_t BloomEnabled;
            float   BloomStrength;
            int32_t AdditionalColorCorrect;
        };

        // clang-format off
        mFinalPipeline.PushConstants(cmd, PCData{
            .BloomEnabled           = static_cast<int32_t>(mBloomEnabled),
            .BloomStrength          = mBloomStrength,
            .AdditionalColorCorrect = !vkutils::IsFormatSRGB(mCtx.ActiveSwapchain->Format),
        });
        // clang-format on

        uint32_t resX = mFinalTarget->Img.Info.extent.width;
        uint32_t resY = mFinalTarget->Img.Info.extent.height;

        mFinalPipeline.Dispatch(cmd, resX, resY);
    }

    barrier::GeneralToTransferSrc(cmd, mFinalTarget->Img);
}