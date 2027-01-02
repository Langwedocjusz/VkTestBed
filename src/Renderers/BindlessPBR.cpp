#include "BindlessPBR.h"
#include "Pch.h"

#include "Camera.h"
#include "Common.h"
#include "Descriptor.h"
#include "GeometryData.h"
#include "ImGuiUtils.h"
#include "Pipeline.h"
#include "Renderer.h"
#include "Sampler.h"
#include "Scene.h"
#include "Vassert.h"
#include "VkEnums.h"
#include "VulkanContext.h"

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/matrix.hpp>

#include <imgui.h>

#include "volk.h"

#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

// === Index Manager Implementation: =================================================

static size_t GetIndexTypeSize(VkIndexType type)
{
    size_t ret = 0;

    switch (type)
    {
        case VK_INDEX_TYPE_UINT16: {
            ret = 2;
            break;
        }
        case VK_INDEX_TYPE_UINT32: {
            ret = 4;
            break;
        }
        default:
            vpanic("Unsupported index type.");
    }

    return ret;
}

BindlessPbrRenderer::IndexDataManager::IndexDataManager(VulkanContext &ctx, size_t count)
    : mCtx(ctx)
    , mIndexSize(GetIndexTypeSize(BindlessPbrRenderer::IndexType))
    , mIndexBuffer(Buffer::MakeIndex(ctx, "BindlessPBRIndexDataManagerIndexBuffer", mIndexSize * count))
    , mAllocatedCount(0)
{
}

BindlessPbrRenderer::IndexRange BindlessPbrRenderer::IndexDataManager::AllocatePrimitive(const ScenePrimitive &prim)
{
    auto &data = prim.Data.IndexData;

    const auto startIdx = mAllocatedCount;
    const auto idxCount = prim.Data.IndexCount;

    vassert(mIndexSize * idxCount == data.Size);

    // Copy index data to staging buffer:
    Buffer::ThinInfo stagingInfo{
        .Name = "IndexDataManagerStagingBuffer",
        .Size = data.Size,
    };
    Buffer stagingBuffer = Buffer::MakeStaging(mCtx, stagingInfo);

    stagingBuffer.Upload(data.Data, data.Size);

    // Issue copy:
    auto byteOffset = startIdx * mIndexSize;

    mCtx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) {
        Buffer::CopyContents(cmd, stagingBuffer, mIndexBuffer, data.Size, byteOffset);
    });

    // Bump allocated count:
    mAllocatedCount += idxCount;

    return IndexRange{.First = startIdx, .Count = static_cast<uint32_t>(idxCount)};
}

void BindlessPbrRenderer::IndexDataManager::BindIndexBuffer(VkCommandBuffer cmd)
{
    vkCmdBindIndexBuffer(cmd, mIndexBuffer.Handle, 0, BindlessPbrRenderer::IndexType);
}

// === Drawable Implementation: ======================================================

BindlessPbrRenderer::Drawable::Drawable(
    VulkanContext &ctx, IndexDataManager &manager, const ScenePrimitive &prim, const std::string &debugName
)
    : VertexBuffer(Buffer::MakeVertexStorage(ctx, debugName, prim.Data.VertexData))
    , VertexCount(static_cast<uint32_t>(prim.Data.VertexCount))
    , Bbox(prim.Data.BBox)
{
    // Emplace indices into global index buffer:
    auto range = manager.AllocatePrimitive(prim);

    FirstIndex = range.First;
    IndexCount = range.Count;
}

bool BindlessPbrRenderer::Drawable::EarlyBail(glm::mat4 viewProj)
{
    if (Instances.empty())
        return true;

    if (Instances.size() == 1)
    {
        if (!Bbox.IsInView(viewProj * Instances[0].Transform))
        {
            return true;
        }
    }

    return false;
}

bool BindlessPbrRenderer::Drawable::IsVisible(glm::mat4 viewProj, size_t instanceIdx)
{
    return Bbox.IsInView(viewProj * Instances[instanceIdx].Transform);
}

void BindlessPbrRenderer::Drawable::Draw(VkCommandBuffer cmd)
{
    vkCmdDrawIndexed(cmd, IndexCount, 1, FirstIndex, 0, 0);
}

// === Renderer Implementation: ======================================================

BindlessPbrRenderer::BindlessPbrRenderer(VulkanContext &ctx, ShaderManager &manager, FrameInfo &info, Camera &camera)
    : IRenderer(ctx, manager, info, camera)
    , mCullPipeline(ctx)
    , mZPrepassOpaquePipeline(ctx)
    , mZPrepassAlphaPipeline(ctx)
    , mMainPipeline(ctx)
    , mStencilPipeline(ctx)
    , mOutlinePipeline(ctx)
    , mObjectIdPipeline(ctx)
    , mCamDynamicUBO(ctx, info, sizeof(mCamUBOData))
    , mDynamicUBO(ctx, info, sizeof(mUBOData))
    , mIndexDataManager(ctx, IndexBufferCapacity)
    , mSwapchainDeletionQueue(ctx)
{
    // Create static descriptor pool:
    {
        auto staticPoolSizes = Descriptor::PoolCounts{
            .DescriptorSet        = 20,
            .StorageImage         = 20,
            .CombinedImageSampler = 20,
            .UniformBuffer        = 20,
            .StorageBuffer        = 20,
        };

        mStaticDescriptorPool = Descriptor::InitPool(mCtx, staticPoolSizes, mMainDeletionQueue);
    }

    // Setup buffers for multi draw indirect:
    {
        // clang-format off
        using namespace vkenum::buffer_usage;

        auto MakePrimitiveBuffer = [&](const std::string &name) -> Buffer {
            return Buffer(mCtx, {
                .Name  = name,
                .Size  = sizeof(PerPrimitiveData) * PrimitiveBufferCapacity,
                .Usage = StorageBuffer | ShaderDeviceAddress | TransferDst,
            });
        };

        auto MakeInstanceBuffer = [&](const std::string &name) -> Buffer {
            return Buffer(mCtx, {
                .Name  = name,
                .Size  = sizeof(PerInstanceData) * InstanceBufferCapacity,
                .Usage = StorageBuffer | ShaderDeviceAddress | TransferDst,
            });
        };

        auto MakeDrawBuffer = [&](const std::string &name) -> Buffer {
            return Buffer(mCtx, {
                .Name  = name,
                .Size  = sizeof(PerDrawData) * DrawBufferCapacity,
                .Usage = StorageBuffer | ShaderDeviceAddress | IndirectBuffer,
            });
        };

        auto MakeDrawCountBuffer = [&](const std::string &name) -> Buffer {
            // NOTE: TransferDst needed here to make VkCmdFillBuffer work:
            return Buffer(mCtx, {
                .Name  = name,
                .Size  = 1 * sizeof(uint32_t),
                .Usage = StorageBuffer | ShaderDeviceAddress | TransferDst | IndirectBuffer,
            });
        };

        auto MakeIndirectBuffers = [&](const std::string &name, Buffer &primBuf, Buffer &instBuf) -> IndirectBuffers {
            return IndirectBuffers{
                .Primitive = &primBuf,
                .Instance  = &instBuf,
                .Draw      = MakeDrawBuffer(name + "DrawBuffer"),
                .Count     = MakeDrawCountBuffer(name + "CountBuffer"),
            };
        };

        mPrimitiveBufferOpaque  = MakePrimitiveBuffer("BindlessPBRPrimitiveBufferOpaque");
        mPrimitiveBufferMasked  = MakePrimitiveBuffer("BindlessPBRPrimitiveBufferMasked");
        mPrimitiveBufferBlended = MakePrimitiveBuffer("BindlessPBRPrimitiveBufferBlended");

        mInstanceBufferOpaque  = MakeInstanceBuffer("BindlessPBRInstanceBufferOpaque");
        mInstanceBufferMasked  = MakeInstanceBuffer("BindlessPBRInstanceBufferMasked");
        mInstanceBufferBlended = MakeInstanceBuffer("BindlessPBRInstanceBufferBlended");

        //mDrawBufferOpaque  = MakeDrawBuffer("BindlessPBRDrawBufferOpaque");
        //mDrawBufferMasked  = MakeDrawBuffer("BindlessPBRDrawBufferMasked");
        //mDrawBufferBlended = MakeDrawBuffer("BindlessPBRDrawBufferBlended");
        //mDrawCountsBuffer = MakeDrawCountBuffer("BindlessPBRDrawCountsBuffer");

        mIndirectBuffersOpaque  = MakeIndirectBuffers("BindlessPBROpaque", *mPrimitiveBufferOpaque, *mInstanceBufferOpaque);
        mIndirectBuffersMasked  = MakeIndirectBuffers("BindlessPBRMasked", *mPrimitiveBufferMasked, *mInstanceBufferMasked);
        mIndirectBuffersBlended = MakeIndirectBuffers("BindlessPBRBlended", *mPrimitiveBufferBlended, *mInstanceBufferBlended);

        for (size_t i=0; i<ShadowmapHandler::NumCascades; i++)
        {
            auto opaqueBuf = MakeIndirectBuffers("BindlessPBRShadowOpaque", *mPrimitiveBufferOpaque, *mInstanceBufferOpaque);
            auto maskedBuf = MakeIndirectBuffers("BindlessPBRShadowOpaque", *mPrimitiveBufferMasked, *mInstanceBufferMasked);

            mIndirectBuffersShadowOpaque.push_back(std::move(opaqueBuf));
            mIndirectBuffersShadowMasked.push_back(std::move(maskedBuf));
        }

        // clang-format on
    }

    // Setup global bindless material descriptor set:
    {
        // TODO: Fetch max supported images. (Theoretically min spec is 500k?)
        constexpr uint32_t NUM_BINDLESS_IMAGES = 16000;

        auto bindlessPoolSizes = Descriptor::PoolCounts{
            .DescriptorSet        = 1,
            .CombinedImageSampler = NUM_BINDLESS_IMAGES,
            .StorageBuffer        = 1,
        };

        auto bindlessPoolFlags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;

        mMaterialDescriptorPool = Descriptor::InitPool(mCtx, bindlessPoolSizes, mMainDeletionQueue, bindlessPoolFlags);

        // TODO: Using combined samplers here is suboptimal. Switch to one sampler and raw images.
        // clang-format off
        mMaterialDescriptorSetLayout = 
            DescriptorSetLayoutBuilder("BindlessPBRMaterialDescriptorSetLayout")
                .AddStorageBuffer(0, VK_SHADER_STAGE_FRAGMENT_BIT)    
                .AddCombinedSampler(1, VK_SHADER_STAGE_FRAGMENT_BIT, NUM_BINDLESS_IMAGES, true)
                .Build(mCtx, mMainDeletionQueue);
        // clang-format on

        mMaterialDescriptorSet = Descriptor::AllocateBindless(
            mCtx, mMaterialDescriptorPool, mMaterialDescriptorSetLayout, NUM_BINDLESS_IMAGES
        );
    }

    // Create the material texture sampler:
    {
        // clang-format off
        mMaterialSampler = 
            SamplerBuilder("BindlessPbrMaterialSampler")
                .SetMagFilter(VK_FILTER_LINEAR)
                .SetMinFilter(VK_FILTER_LINEAR)
                .SetAddressMode(VK_SAMPLER_ADDRESS_MODE_REPEAT)
                .SetMipmapMode(VK_SAMPLER_MIPMAP_MODE_LINEAR)
                .SetMaxLod(12.0f)
                .EnableMaxAnisotropy()
                .Build(mCtx, mMainDeletionQueue);
        // clang-format on
    }

    // Initialize material SSBO:
    {
        using namespace vkenum::buffer_usage;

        constexpr uint32_t NUM_MATERIALS = 4000; // TODO: Arbitrary value

        // clang-format off
        mMaterialSSBO = Buffer(ctx, {
            .Name  = "BindlessPBRMaterialSSBO",
            .Size  = NUM_MATERIALS * sizeof(MaterialData),
            .Usage = StorageBuffer | TransferDst,
        });
        // clang-format on
    }

    // Create the default textures:
    {
        // clang-format off
        auto albedoData    = ImageData::SinglePixel(Pixel{255, 255, 255, 255}, false);
        auto roughnessData = ImageData::SinglePixel(Pixel{0,   255, 255,   0},  true);
        auto normalData    = ImageData::SinglePixel(Pixel{128, 128, 255,   0},  true);

        mDefaultAlbedo    = Texture::FromData(mCtx, "DefaultAlbedo",    albedoData);
        mDefaultRoughness = Texture::FromData(mCtx, "DefaultRoughness", roughnessData);
        mDefaultNormal    = Texture::FromData(mCtx, "DefaultNormal",    normalData);
        // clang-format on
    }

    // Initialize material descriptor:
    {
        using namespace Descriptor::Write;

        std::array defaultImageViews = {
            mDefaultAlbedo->View,
            mDefaultRoughness->View,
            mDefaultNormal->View,
        };

        // clang-format off
        Descriptor::Update(mCtx, mMaterialDescriptorSet, {
            {.Binding = 0, .Data = StorageBuffers(*mMaterialSSBO)},
            {.Binding = 1, .Data = CombinedSamplers(defaultImageViews, mMaterialSampler)},
        });
        // clang-format on
    }

    // Build the descriptor sets for the dynamic uniform buffer:
    {
        using namespace std::ranges::views;
        using namespace Descriptor::Write;

        auto stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        // clang-format off
        auto layout = 
            DescriptorSetLayoutBuilder("BindlessPbrDynamicDescriptorSetLayout")
                .AddUniformBuffer(0, stageFlags)
                .AddUniformBuffer(1, stageFlags)
                .Build(mCtx, mMainDeletionQueue);
        // clang-format on

        mDynamicDS.emplace(ctx, mStaticDescriptorPool, info, layout);

        // Update descriptor sets:
        auto dynSets = mDynamicDS->DescriptorSets();
        auto camBufs = mCamDynamicUBO.GetBuffers();
        auto dynBufs = mDynamicUBO.GetBuffers();

        for (auto [set, camBuf, dynBuf] : zip(dynSets, camBufs, dynBufs))
        {
            // clang-format off
            Descriptor::Update(ctx, set, {
                {0, UniformBuffers(camBuf)},
                {1, UniformBuffers(dynBuf)},
            });
            // clang-format on
        }
    }

    // Build the static descriptor set for ao/shadows etc:
    {
        // clang-format off
        mAuxDescriptorSetLayout = 
            DescriptorSetLayoutBuilder("BindlessPbrShadowmapDescriptorLayout")
                .AddCombinedSampler(0, VK_SHADER_STAGE_FRAGMENT_BIT)
                .AddCombinedSampler(1, VK_SHADER_STAGE_FRAGMENT_BIT)
                .Build(ctx, mMainDeletionQueue);
        // clang-format on

        mAuxDescriptorSet = Descriptor::Allocate(mCtx, mStaticDescriptorPool, mAuxDescriptorSetLayout);
    }

    // Initilize the subcomponents:
    {
        EnvironmentHandler::BackgroundInfo envInfo{
            .ColorFormat = RenderTargetFormat,
            .DepthFormat = DepthStencilFormat,
            .SampleCount = mMultisample,
        };

        ShadowmapHandler::PipelineInfo shadowInfo{
            .VertexLayout         = mGeometryLayout.VertexLayout,
            .MaterialDSLayout     = mMaterialDescriptorSetLayout,
            .ColorFormat          = RenderTargetFormat,
            .DepthFormat          = DepthStencilFormat,
            .CurrentMultisampling = mMultisample,
            .ShaderDefines        = {"MATERIAL_BINDLESS"},
        };

        mEnvHandler.emplace(mCtx, mShaderManager, mStaticDescriptorPool, envInfo);
        mShadowmapHandler.emplace(mCtx, mShaderManager, shadowInfo);
        mAOHandler.emplace(mCtx, mShaderManager, camera, mStaticDescriptorPool);
        mPostProcessor.emplace(mCtx, mShaderManager, mStaticDescriptorPool);
    }

    // Build the owned graphics pipelines:
    RebuildOwnPipelines();
}

BindlessPbrRenderer::~BindlessPbrRenderer()
{
}

VkCompareOp BindlessPbrRenderer::GetMainCompareOp() const
{
    if (mEnablePrepass)
        return VK_COMPARE_OP_EQUAL;
    else
        return VK_COMPARE_OP_LESS;
}

void BindlessPbrRenderer::DisableBlending(VkCommandBuffer cmd)
{
    VkBool32 blendEnables[] = {VK_FALSE};
    vkCmdSetColorBlendEnableEXT(cmd, 0, 1, blendEnables);
    vkCmdSetDepthCompareOp(cmd, GetMainCompareOp());
}

void BindlessPbrRenderer::EnableBlending(VkCommandBuffer cmd)
{
    VkBool32 blendEnables[] = {VK_TRUE};
    vkCmdSetColorBlendEnableEXT(cmd, 0, 1, blendEnables);
    vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_LESS);
}

void BindlessPbrRenderer::RebuildOwnPipelines()
{
    // clang-format off
    mCullPipeline.Rebuild(mShaderManager, {
        .DebugName = "BindlessPbrCullPipeline",
        .Source    = ShaderSource("Cull.comp", {}),
    });

    mZPrepassOpaquePipeline.Rebuild(mShaderManager, {
        .DebugName           = "BindlessPbrOpaquePrepassPipeline",
        .VertexSource        = ShaderSource{"ZPrepassOpaque.vert", {"MATERIAL_BINDLESS"}},
        .DepthFormat         = DepthStencilFormat,
        .StencilFormat       = DepthStencilFormat,
        .DepthTest           = true,
        .SampleCount         = mMultisample,
        .DynamicState        = {VK_DYNAMIC_STATE_CULL_MODE},
        .DescriptorOverrides = {{0, mDynamicDS->DescriptorSetLayout()}},
    });

    mZPrepassAlphaPipeline.Rebuild(mShaderManager, {
        .DebugName           = "BindlessPbrAlphaPrepassPipeline",
        .VertexSource        = ShaderSource{"ZPrepassAlpha.vert", {"MATERIAL_BINDLESS"}},
        .FragmentSource      = ShaderSource{"ZPrepassAlpha.frag", {"MATERIAL_BINDLESS"}},
        .DepthFormat         = DepthStencilFormat,
        .StencilFormat       = DepthStencilFormat,
        .DepthTest           = true,
        .SampleCount         = mMultisample,
        .DynamicState        = {
            VK_DYNAMIC_STATE_CULL_MODE, 
            VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT
        },
        .DescriptorOverrides = {
            {0, mDynamicDS->DescriptorSetLayout()}, 
            {1, mMaterialDescriptorSetLayout}
        },
    });

    mMainPipeline.Rebuild(mShaderManager, {
        .DebugName      = "BindlessPbrMainPipeline",
        .VertexSource   = ShaderSource{"MinimalPBR.vert", {"MATERIAL_BINDLESS"}},
        .FragmentSource = ShaderSource{"MinimalPBR.frag", {"MATERIAL_BINDLESS"}},
        .ColorFormat    = RenderTargetFormat,
        .DepthFormat    = DepthStencilFormat,
        .StencilFormat  = DepthStencilFormat,
        .DepthTest      = true,
        .DepthCompareOp = GetMainCompareOp(),
        .Blending       = true,
        .SampleCount    = mMultisample,
        .DynamicState   = {
            VK_DYNAMIC_STATE_CULL_MODE,
            VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, 
            VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
            VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT
        },
        .DescriptorOverrides = {
            {0, mDynamicDS->DescriptorSetLayout()},
            {1, mEnvHandler->GetLightingDSLayout()},
            {2, mAuxDescriptorSetLayout},
            {3, mMaterialDescriptorSetLayout}
        }
    });

    VkStencilOpState stencilWriteState{
        .failOp      = VK_STENCIL_OP_REPLACE,
        .passOp      = VK_STENCIL_OP_REPLACE,
        .depthFailOp = VK_STENCIL_OP_REPLACE,
        .compareOp   = VK_COMPARE_OP_ALWAYS,
        .compareMask = ~0u,
        .writeMask   = ~0u,
        .reference   = 1,
    };

    mStencilPipeline.Rebuild(mShaderManager, {
        .DebugName           = "BindlessPbrStencilPipeline",
        .VertexSource        = ShaderSource{"outline/Stencil.vert", {"MATERIAL_BINDLESS"}},
        .FragmentSource      = ShaderSource{"outline/Stencil.frag", {"MATERIAL_BINDLESS"}},
        .CullMode            = VK_CULL_MODE_NONE,
        .DepthFormat         = DepthStencilFormat,
        .StencilFormat       = DepthStencilFormat,
        .DepthTest           = true,
        .DepthCompareOp      = VK_COMPARE_OP_ALWAYS,
        .StencilTest         = true,
        .StencilFront        = stencilWriteState,
        .StencilBack         = stencilWriteState,
        .SampleCount         = mMultisample,
        .DescriptorOverrides = {
            {0, mDynamicDS->DescriptorSetLayout()}, 
            {1, mMaterialDescriptorSetLayout}
        },
    });

    VkStencilOpState stencilOutlineState{
        .failOp      = VK_STENCIL_OP_KEEP,
        .passOp      = VK_STENCIL_OP_REPLACE,
        .depthFailOp = VK_STENCIL_OP_KEEP,
        .compareOp   = VK_COMPARE_OP_NOT_EQUAL,
        .compareMask = ~0u,
        .writeMask   = 0u,
        .reference   = 1,
    };

    mOutlinePipeline.Rebuild(mShaderManager, {
        .DebugName           = "BindlessPbrOutlinePipeline",
        .VertexSource        = ShaderSource{"outline/Outline.vert", {"MATERIAL_BINDLESS"}},
        .FragmentSource      = ShaderSource{"outline/Outline.frag", {"MATERIAL_BINDLESS"}},
        .CullMode            = VK_CULL_MODE_NONE,
        .ColorFormat         = RenderTargetFormat,
        .DepthFormat         = DepthStencilFormat,
        .StencilFormat       = DepthStencilFormat,
        .DepthTest           = true,
        .DepthCompareOp      = VK_COMPARE_OP_ALWAYS,
        .StencilTest         = true,
        .StencilFront        = stencilOutlineState,
        .StencilBack         = stencilOutlineState,
        .SampleCount         = mMultisample,
        .DescriptorOverrides = {
            {0, mDynamicDS->DescriptorSetLayout()}, 
            {1, mMaterialDescriptorSetLayout}
        },
    });

    mObjectIdPipeline.Rebuild(mShaderManager, {
        .DebugName           = "BindlessPbrObjectIdPipeline",
        .VertexSource        = ShaderSource{"outline/ObjectId.vert", {"MATERIAL_BINDLESS"}},
        .FragmentSource      = ShaderSource{"outline/ObjectId.frag", {"MATERIAL_BINDLESS"}},
        .ColorFormat         = PickingTargetFormat,
        .DepthFormat         = PickingDepthFormat,
        .DepthTest           = true,
        .DynamicState        = {VK_DYNAMIC_STATE_CULL_MODE},
        .DescriptorOverrides = {
            {0, mDynamicDS->DescriptorSetLayout()}, 
            {1, mMaterialDescriptorSetLayout}
        },
    });
    // clang-format on
}

void BindlessPbrRenderer::RebuildPipelines()
{
    RebuildOwnPipelines();

    // Rebuild component pipelines as well:
    EnvironmentHandler::BackgroundInfo envInfo{
        .ColorFormat = RenderTargetFormat,
        .DepthFormat = DepthStencilFormat,
        .SampleCount = mMultisample,
    };

    ShadowmapHandler::PipelineInfo shadowInfo{
        .VertexLayout         = mGeometryLayout.VertexLayout,
        .MaterialDSLayout     = mMaterialDescriptorSetLayout,
        .ColorFormat          = RenderTargetFormat,
        .DepthFormat          = DepthStencilFormat,
        .CurrentMultisampling = mMultisample,
        .ShaderDefines        = {"MATERIAL_BINDLESS"},
    };

    mEnvHandler->RebuildPipelines(envInfo);
    mShadowmapHandler->RebuildPipelines(shadowInfo);
    mAOHandler->RebuildPipelines();
    mPostProcessor->RebuildPipelines();
}

void BindlessPbrRenderer::RecreateSwapchainResources()
{
    using namespace vkenum::image_usage;
    using namespace Descriptor::Write;

    mSwapchainDeletionQueue.flush();

    if (mMultisample == VK_SAMPLE_COUNT_1_BIT)
    {
        mRenderTargetMsaa = std::nullopt;
        mDepthStencilMsaa = std::nullopt;
    }

    // Create the render target:
    auto ScaleResolution = [this](uint32_t res) {
        return static_cast<uint32_t>(mInternalResolutionScale * static_cast<float>(res));
    };

    const VkExtent2D drawExtent{
        .width  = ScaleResolution(mCtx.ActiveSwapchain->Extent.width),
        .height = ScaleResolution(mCtx.ActiveSwapchain->Extent.height),
    };

    // Create the base render targets:
    // clang-format off
    mRenderTarget = Texture::Make2D(mCtx, {
        .Name   = "RenderTarget",
        .Extent = drawExtent,
        .Format = RenderTargetFormat,
        .Usage  = ColorAttachment | Sampled,
        .Layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    });

    mDepthStencilBuffer = Texture::Make2D(mCtx, {
        .Name   = "DepthBuffer",
        .Extent = drawExtent,
        .Format = DepthStencilFormat,
        .Usage  = DepthStencil | Sampled,
        .Layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
    });

    // If multisampling used, create intermediate buffer, before resolve:
    if (mMultisample != VK_SAMPLE_COUNT_1_BIT)
    {
        mRenderTargetMsaa = Texture::Make2D(mCtx, {
            .Name          = "RenderTargetMSAA",
            .Extent        = drawExtent,
            .Format        = RenderTargetFormat,
            .Usage         = ColorAttachment | Sampled,
            .Layout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .Multisampling = mMultisample,
        });

        mDepthStencilMsaa = Texture::Make2D(mCtx, {
            .Name          = "DepthBufferMSAA",
            .Extent        = drawExtent,
            .Format        = DepthStencilFormat,
            .Usage         = DepthStencil | Sampled,
            .Layout        = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .Multisampling = mMultisample,
        });
    }
    // clang-format on

    // Create depth-only view (without stencil) for the depth buffer:
    mDepthOnlyView = mDepthStencilBuffer->Img.MakeView({
        .Name           = "DepthOnlyView",
        .AspectOverride = VK_IMAGE_ASPECT_DEPTH_BIT,
    });
    mSwapchainDeletionQueue.push_back(mDepthOnlyView);

    // (Re)Create AO related resources:
    mAOHandler->RecreateSwapchainResources(mDepthStencilBuffer->Img, mDepthOnlyView, drawExtent);

    // (Re)Create postfx related resources:
    mPostProcessor->RecreateSwapchainResources(mRenderTarget->Img, mRenderTarget->View);

    // Update auxiliary descriptor set:
    {
        auto [shadowView, shadowSampler] = mShadowmapHandler->GetViewAndSampler();
        auto [aoView, aoSampler]         = mAOHandler->GetViewAndSampler();

        // clang-format off
        Descriptor::Update(mCtx, mAuxDescriptorSet, {
            {.Binding=0, .Data=CombinedSamplers(shadowView, shadowSampler)},
            {.Binding=1, .Data=CombinedSamplers(aoView, aoSampler)},
        });
        // clang-format on
    }
}

void BindlessPbrRenderer::OnUpdate([[maybe_unused]] float deltaTime)
{
    using namespace Descriptor::Write;

    mShadowmapHandler->OnUpdate(mCamera, mEnvHandler->GetLightDir(), mSceneAABB);

    if (mAOHandler->RecreateRequested())
    {
        vkDeviceWaitIdle(mCtx.Device);
        mAOHandler->RecreateSwapchainResources();

        auto [aoView, aoSampler] = mAOHandler->GetViewAndSampler();

        // clang-format off
        Descriptor::Update(mCtx, mAuxDescriptorSet, {
            {.Binding = 1, .Data = CombinedSamplers(aoView, aoSampler)},
        });
        // clang-format on
    }

    glm::vec2 drawExtent{
        mRenderTarget->Img.Info.extent.width,
        mRenderTarget->Img.Info.extent.height,
    };

    // Update light/camera uniform buffer data:
    mCamUBOData.CameraViewProjection = mCamera.GetViewProj();
    mCamUBOData.ViewPos              = mCamera.GetPos();
    mCamUBOData.ViewFront            = mCamera.GetFront();

    mUBOData.ShadowMatrices              = mShadowmapHandler->GetMatrices();
    mUBOData.ShadowBounds                = mShadowmapHandler->GetBounds();
    mUBOData.ShadowTexelSizes            = mShadowmapHandler->GetTexelSizes();
    mUBOData.AOEnabled                   = mEnableAO;
    mUBOData.NormalMappingShadowsEnabled = mEnableNormalMappingShadows;
    mUBOData.AlphaToCoverageEnabled      = mEnableAlphaToCoverage;
    mUBOData.DrawExtent                  = drawExtent;
}

void BindlessPbrRenderer::OnImGui()
{
    ImGui::Begin("Renderer settings");

    ImGui::Text("Num Single Sided: %zu", mOpaqueDrawableKeys.size());
    ImGui::Text("Num Double Sided: %zu", mMaskedDrawableKeys.size());
    ImGui::Text("Num Blended: %zu", mBlendedDrawableKeys.size());

    if (ImGui::Checkbox("Z Prepass", &mEnablePrepass))
    {
        if (!mEnablePrepass)
            mEnableAO = false;

        vkDeviceWaitIdle(mCtx.Device);

        RecreateSwapchainResources();
        RebuildPipelines();
    }

    if (mEnablePrepass)
    {
        if (ImGui::Checkbox("Ambient Occlusion##Toggle", &mEnableAO))
        {
            vkDeviceWaitIdle(mCtx.Device);

            RecreateSwapchainResources();
            RebuildPipelines();
        }
    }

    ImGui::Checkbox("Alpha To Coverage", &mEnableAlphaToCoverage);
    ImGui::Checkbox("Normal Mapping Shadows", &mEnableNormalMappingShadows);

    ImGui::SliderFloat("Directional Factor", &mUBOData.DirectionalFactor, 0.0f, 6.0f);
    ImGui::SliderFloat("Environment Factor", &mUBOData.EnvironmentFactor, 0.0f, 1.0f);
    ImGui::SliderFloat("Environment Saturation", &mUBOData.EnvSaturation, 0.0f, 2.0f);

    ImGui::SliderFloat("Shadow Bias Light", &mUBOData.ShadowBiasLight, 0.0f, 3.0f);
    ImGui::SliderFloat("Shadow Bias Normal", &mUBOData.ShadowBiasNormal, 0.0f, 3.0f);

    if (ImGui::CollapsingHeader("PostFX"))
    {
        mPostProcessor->OnImGui();
    }

    if (ImGui::CollapsingHeader("Render Target"))
    {
        ImGui::SliderFloat("Internal Res Scale", &mInternalResolutionScale, 0.25f, 2.0f);

        static int        choice  = 2;
        static std::array options = {"1x", "2x", "4x", "8x"};

        imutils::Combo("Multisampling", choice, options);

        if (ImGui::Button("Recreate"))
        {
            vkDeviceWaitIdle(mCtx.Device);

            const std::array options{
                VK_SAMPLE_COUNT_1_BIT,
                VK_SAMPLE_COUNT_2_BIT,
                VK_SAMPLE_COUNT_4_BIT,
                VK_SAMPLE_COUNT_8_BIT,
            };

            mMultisample = options[choice];

            RecreateSwapchainResources();
            // Pipelines also need to be rebuilt when render target changes:
            RebuildPipelines();
        }
    }

    if (ImGui::CollapsingHeader("Shadowmap"))
        mShadowmapHandler->OnImGui();

    if (ImGui::CollapsingHeader("Ambient Occlusion"))
        mAOHandler->OnImGui();

    ImGui::End();
}

void BindlessPbrRenderer::OnRender([[maybe_unused]] std::optional<SceneKey> highlightedObj)
{
    auto &cmd = mFrame.CurrentCmd();

    // This is not OnUpdate, since uniform buffers are per-image index
    // and as such need to be acquired after new image index is set.
    mCamDynamicUBO.UpdateData(&mCamUBOData, sizeof(mCamUBOData));
    mDynamicUBO.UpdateData(&mUBOData, sizeof(mUBOData));

    DrawStats stats{};

    ShadowPass(cmd, stats);

    MainVisibilityPass(cmd, stats);

    if (mEnablePrepass)
    {
        Prepass(cmd, stats);

        if (mEnableAO)
        {
            bool msaa = (mMultisample != VK_SAMPLE_COUNT_1_BIT);

            barrier::Depth2ToSampledComp(cmd, mDepthStencilBuffer->Img, msaa);
            mAOHandler->RunAOPass(cmd);
            barrier::Depth2ToRenderAfterComp(cmd, mDepthStencilBuffer->Img, msaa);
        }
    }

    barrier::SampledToColor(cmd, mRenderTarget->Img);
    MainPass(cmd, stats);

    // TODO: This should be moved after postfx
    // and write to the final target:
    if (highlightedObj.has_value())
        OutlinePass(cmd, *highlightedObj);

    barrier::ColorToSampledComp(cmd, mRenderTarget->Img);
    mPostProcessor->RunPostProcessPass(cmd);

    mFrame.Stats.NumTriangles = stats.NumIdx / 3;
    mFrame.Stats.NumDraws     = stats.NumDraws;
    mFrame.Stats.NumBinds     = stats.NumBinds;
}

void BindlessPbrRenderer::ShadowPass(VkCommandBuffer cmd, DrawStats &stats)
{
    (void)stats;

    auto matrices = mShadowmapHandler->GetMatrices();

    for (size_t i=0; i<ShadowmapHandler::NumCascades; i++)
    {
        PrepareIndirectDraws(cmd, mIndirectBuffersShadowOpaque[i], matrices[i], mInstanceCountOpaque);
        PrepareIndirectDraws(cmd, mIndirectBuffersShadowMasked[i], matrices[i], mInstanceCountMasked);
    }

    auto drawOpaque = [&](VkCommandBuffer cmd, glm::mat4 viewProj, size_t idx) {
        auto &buffers = mIndirectBuffersShadowOpaque[idx];
        
        ShadowmapHandler::PCData data{
            .LightVP    = viewProj,
            .DrawBuffer = *buffers.Draw.Address,
            .Padding    = {0,0}
        };
        mShadowmapHandler->PushConstantOpaque(cmd, data);

        vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);
        DrawIndirect(cmd, buffers);
    };

    auto drawAlpha = [&](VkCommandBuffer cmd, glm::mat4 viewProj, size_t idx) {
        auto &buffers = mIndirectBuffersShadowMasked[idx];

        mShadowmapHandler->BindAlphaMaterialDS(cmd, mMaterialDescriptorSet);
        
        ShadowmapHandler::PCData data{
            .LightVP    = viewProj,
            .DrawBuffer = *buffers.Draw.Address,
            .Padding    = {0,0}
        };
        mShadowmapHandler->PushConstantOpaque(cmd, data);

        vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
        DrawIndirect(cmd, buffers);
    };

    mIndexDataManager.BindIndexBuffer(cmd);
    mShadowmapHandler->DrawShadowmaps(cmd, drawOpaque, drawAlpha);
}

void BindlessPbrRenderer::PrepareIndirectDraws(VkCommandBuffer cmd, IndirectBuffers &buffers, glm::mat4 viewProj, int32_t instanceCount)
{
    // Synchronize zeroing and previous frame reads:
    barrier::ReadToFill(cmd, buffers.Count);

    // Zero count buffer:
    vkCmdFillBuffer(cmd, buffers.Count.Handle, 0, VK_WHOLE_SIZE, 0);

    // Synchronize zeroing and cull shader:
    barrier::FillToCull(cmd, buffers.Count);

    // Dispatch cull shader:
    struct PCData{
        glm::mat4          ViewProjection;
        VkDeviceAddress    PrimBuf;
        VkDeviceAddress    InstBuf;
        VkDeviceAddress    DrawBuf;
        VkDeviceAddress    CountBuf;
        int32_t            InstanceCount;
        std::array<uint,3> Padding;
    };
    
    PCData data{
        .ViewProjection = viewProj,
        .PrimBuf        = *buffers.Primitive->Address,
        .InstBuf        = *buffers.Instance->Address,
        .DrawBuf        = *buffers.Draw.Address,
        .CountBuf       = *buffers.Count.Address,
        .InstanceCount  = instanceCount,
        .Padding        = {0,0,0},
    };

    mCullPipeline.Bind(cmd);
    mCullPipeline.PushConstants(cmd, data);
    mCullPipeline.Dispatch(cmd, instanceCount, 1, 1);

    // Synchronize culling with downstream indirect draws:
    barrier::CullToIndirectSSBO(cmd, buffers.Draw);

    // Synchronize count access with downstream indirect draws
    // TODO: Barrier here could be less restrictive:
    barrier::CullToIndirectSSBO(cmd, buffers.Count);
}

void BindlessPbrRenderer::MainVisibilityPass(VkCommandBuffer cmd, DrawStats &stats)
{
    (void)stats;

    const auto viewProj = mCamUBOData.CameraViewProjection;

    PrepareIndirectDraws(cmd, *mIndirectBuffersOpaque, viewProj, mInstanceCountOpaque);
    PrepareIndirectDraws(cmd, *mIndirectBuffersMasked, viewProj, mInstanceCountMasked);
    PrepareIndirectDraws(cmd, *mIndirectBuffersBlended, viewProj, mInstanceCountBlended); 
}

void BindlessPbrRenderer::Prepass(VkCommandBuffer cmd, DrawStats &stats)
{
    (void)stats;

    auto renderInfo = common::RenderingInfo{
        .Extent          = GetTargetSize(),
        .Depth           = mDepthStencilBuffer->View,
        .DepthHasStencil = true,
    };

    if (mMultisample != VK_SAMPLE_COUNT_1_BIT)
    {
        renderInfo.Depth        = mDepthStencilMsaa->View;
        renderInfo.DepthResolve = mDepthStencilBuffer->View;
    }

    common::BeginRendering(cmd, renderInfo);

    mIndexDataManager.BindIndexBuffer(cmd);

    {
        struct PCData {
            VkDeviceAddress DrawBuffer;
        };

        mZPrepassOpaquePipeline.Bind(cmd);
        common::ViewportScissor(cmd, GetTargetSize());

        mZPrepassOpaquePipeline.BindDescriptorSet(cmd, mDynamicDS->DescriptorSet(), 0);

        mZPrepassOpaquePipeline.PushConstants(cmd, PCData{
            .DrawBuffer = *mIndirectBuffersOpaque->Draw.Address,
        });

        DrawOpaque(cmd);
    }

    {
        struct PCData {
            VkDeviceAddress DrawBuffer;
            int32_t         AlphaToCoverage;
            int32_t         Padding;
        };

        mZPrepassAlphaPipeline.Bind(cmd);
        common::ViewportScissor(cmd, GetTargetSize());

        mZPrepassAlphaPipeline.BindDescriptorSet(cmd, mDynamicDS->DescriptorSet(), 0);
        mZPrepassAlphaPipeline.BindDescriptorSet(cmd, mMaterialDescriptorSet, 1);

        mZPrepassAlphaPipeline.PushConstants(cmd, PCData{
            .DrawBuffer      = *mIndirectBuffersMasked->Draw.Address,
            .AlphaToCoverage = static_cast<int32_t>(mEnableAlphaToCoverage),
            .Padding         = 0,
        });

        vkCmdSetAlphaToCoverageEnableEXT(cmd, mEnableAlphaToCoverage ? VK_TRUE : VK_FALSE);

        DrawMasked(cmd);
    }

    vkCmdEndRendering(cmd);
}

void BindlessPbrRenderer::MainPass(VkCommandBuffer cmd, DrawStats &stats)
{
    auto renderInfo = common::RenderingInfo{
        .Extent          = GetTargetSize(),
        .Color           = mRenderTarget->View,
        .Depth           = mDepthStencilBuffer->View,
        .DepthHasStencil = true,
    };

    if (mEnablePrepass)
        renderInfo.ClearDepth = std::nullopt;

    if (mMultisample != VK_SAMPLE_COUNT_1_BIT)
    {
        renderInfo.Color        = mRenderTargetMsaa->View;
        renderInfo.Depth        = mDepthStencilMsaa->View;
        renderInfo.ColorResolve = mRenderTarget->View;
        renderInfo.DepthResolve = mDepthStencilBuffer->View;
    }

    common::BeginRendering(cmd, renderInfo);

    mMainPipeline.Bind(cmd);
    common::ViewportScissor(cmd, GetTargetSize());

    std::array descriptorSets{
        mDynamicDS->DescriptorSet(),
        mEnvHandler->GetLightingDS(),
        mAuxDescriptorSet,
        mMaterialDescriptorSet,
    };

    mMainPipeline.BindDescriptorSets(cmd, descriptorSets, 0);
    stats.NumBinds += 4;

    mIndexDataManager.BindIndexBuffer(cmd);

    struct PCData {
        VkDeviceAddress DrawBuffer;
    };

    DisableBlending(cmd);
    {
        vkCmdSetAlphaToCoverageEnableEXT(cmd, VK_FALSE);

        mMainPipeline.PushConstants(cmd, PCData{
            .DrawBuffer = *mIndirectBuffersOpaque->Draw.Address,
        });

        DrawOpaque(cmd);
    }
    {
        vkCmdSetAlphaToCoverageEnableEXT(cmd, mEnableAlphaToCoverage ? VK_TRUE : VK_FALSE);
        
        mMainPipeline.PushConstants(cmd, PCData{
            .DrawBuffer = *mIndirectBuffersMasked->Draw.Address,
        });

        DrawMasked(cmd);
    }

    EnableBlending(cmd);
    {
        // TODO: Add sorting by depth:
        vkCmdSetAlphaToCoverageEnableEXT(cmd, VK_FALSE);

        mMainPipeline.PushConstants(cmd, PCData{
            .DrawBuffer = *mIndirectBuffersBlended->Draw.Address,
        });

        DrawBlended(cmd);
    }

    // At this point debug visuals from the shadow map can optionally be drawn:
    // TODO: This is kind of ugly, but debug needs to have acces to the main depth
    // buffer. Think about a cleaner way to inject debug visualization rendering.
    mShadowmapHandler->DrawDebugShapes(cmd, mCamUBOData.CameraViewProjection, GetTargetSize());

    // Draw the background:
    auto frustumBack = mCamera.GetFrustumBack();
    mEnvHandler->DrawBackground(cmd, frustumBack, GetTargetSize());

    vkCmdEndRendering(cmd);
}

void BindlessPbrRenderer::OutlinePass(VkCommandBuffer cmd, SceneKey highlightedObj)
{
    // TODO: Implement this:
    (void)cmd; (void)highlightedObj;
    /*
    // Update selected drawables list if necessary:
    if (highlightedObj != mLastHighlightedObjKey)
    {
        mSelectedDrawableInstances.clear();

        for (auto &[key, list] : mObjectCache)
        {
            if (key == highlightedObj)
            {
                for (auto value : list)
                    mSelectedDrawableInstances.push_back(value);
            }
        }

        mLastHighlightedObjKey = highlightedObj;
    }

// Push Constants layout for outline pass:
#pragma pack(push, 4)
    struct PCData {
        glm::mat4       Model;
        VkDeviceAddress VertexBuffer;
        int32_t         MaterialIdx;
    };
#pragma pack(pop)

    // Draw to stencil:
    // TODO: this does no check to see if the current drawable is double sided
    // and wheter or not the vkCullState is set accordingly.
    {
        auto renderInfo = common::RenderingInfo{
            .Extent          = GetTargetSize(),
            .Depth           = mDepthStencilBuffer->View,
            .DepthHasStencil = true,
            .ClearDepth      = std::nullopt,
        };

        if (mMultisample != VK_SAMPLE_COUNT_1_BIT)
        {
            renderInfo.Depth        = mDepthStencilMsaa->View;
            renderInfo.DepthResolve = mDepthStencilBuffer->View;
        }

        common::BeginRendering(cmd, renderInfo);

        mStencilPipeline.Bind(cmd);
        common::ViewportScissor(cmd, GetTargetSize());

        mStencilPipeline.BindDescriptorSet(cmd, mDynamicDS->DescriptorSet(), 0);
        mStencilPipeline.BindDescriptorSet(cmd, mMaterialDescriptorSet, 1);

        mIndexDataManager.BindIndexBuffer(cmd);

        for (auto [drawableKey, instanceId] : mSelectedDrawableInstances)
        {
            auto &drawable = mDrawables.at(drawableKey);

            // Do frustum culling:
            if (!drawable.IsVisible(mCamUBOData.CameraViewProjection, instanceId))
                break;

            // Bind all per-drawable resources:
            // drawable.BindGeometryBuffers(cmd);

            // Push per-instance data:
            auto &model = drawable.Instances.at(instanceId).Transform;

            // clang-format off
            mStencilPipeline.PushConstants(cmd, PCData{
                .Model          = model,
                .VertexBuffer   = *drawable.VertexBuffer.Address,
                .MaterialIdx    = drawable.MaterialIdx,
            });
            // clang-format on

            // Draw:
            drawable.Draw(cmd);
        }

        vkCmdEndRendering(cmd);
    }

    // Draw outline:
    {
        auto renderInfo = common::RenderingInfo{
            .Extent          = GetTargetSize(),
            .Color           = mRenderTarget->View,
            .Depth           = mDepthStencilBuffer->View,
            .DepthHasStencil = true,
            .ClearColor      = std::nullopt,
            .ClearDepth      = std::nullopt,
        };

        if (mMultisample != VK_SAMPLE_COUNT_1_BIT)
        {
            renderInfo.Color        = mRenderTargetMsaa->View;
            renderInfo.Depth        = mDepthStencilMsaa->View;
            renderInfo.ColorResolve = mRenderTarget->View;
            renderInfo.DepthResolve = mDepthStencilBuffer->View;
        }

        common::BeginRendering(cmd, renderInfo);

        mOutlinePipeline.Bind(cmd);
        common::ViewportScissor(cmd, GetTargetSize());

        mOutlinePipeline.BindDescriptorSet(cmd, mDynamicDS->DescriptorSet(), 0);
        mOutlinePipeline.BindDescriptorSet(cmd, mMaterialDescriptorSet, 1);

        mIndexDataManager.BindIndexBuffer(cmd);

        for (auto [drawableKey, instanceId] : mSelectedDrawableInstances)
        {
            auto &drawable = mDrawables.at(drawableKey);

            // Do frustum culling:
            if (!drawable.IsVisible(mCamUBOData.CameraViewProjection, instanceId))
                break;

            // Bind all per-drawable resources:
            // drawable.BindGeometryBuffers(cmd);

            // Push per-instance data:
            auto &model = drawable.Instances.at(instanceId).Transform;

            // clang-format off
            mOutlinePipeline.PushConstants(cmd, PCData{
                .Model          = model,
                .VertexBuffer   = *drawable.VertexBuffer.Address,
                .MaterialIdx    = drawable.MaterialIdx,
            });
            // clang-format on

            // Draw:
            drawable.Draw(cmd);
        }

        vkCmdEndRendering(cmd);
    }
    */
}

void BindlessPbrRenderer::RenderObjectId(VkCommandBuffer cmd, float x, float y)
{
    // TODO: Implement this
    (void)cmd; (void)x; (void)y;

    //// Calculate camera matrix:
    //float pixel_dx = 1.0f / static_cast<float>(mRenderTarget->Img.Info.extent.width);
    //float pixel_dy = 1.0f / static_cast<float>(mRenderTarget->Img.Info.extent.height);
    //
    //float xmin = x * pixel_dx * mInternalResolutionScale;
    //float ymin = y * pixel_dy * mInternalResolutionScale;
    //
    //float xmax = xmin + pixel_dx;
    //float ymax = ymin + pixel_dy;
    //
    //glm::mat4 viewProj = mCamera.GetViewProjRestrictedRange(xmin, xmax, ymin, ymax);
    //
    //// Draw all drawables, outputting their object id as fragment color:
    //mObjectIdPipeline.Bind(cmd);
    //common::ViewportScissor(cmd, VkExtent2D{1, 1});
    //
    //mObjectIdPipeline.BindDescriptorSet(cmd, mDynamicDS->DescriptorSet(), 0);
    //mObjectIdPipeline.BindDescriptorSet(cmd, mMaterialDescriptorSet, 1);
    //
    //auto instanceCallback = [this, viewProj](VkCommandBuffer cmd, Drawable &drawable, Instance &instance) {
    //    struct PCData {
    //        glm::mat4       Model;
    //        VkDeviceAddress VertexBuffer;
    //        uint32_t        ObjectId;
    //        int32_t         MaterialIdx;
    //    };
    //    // clang-format off
    //    mObjectIdPipeline.PushConstants(cmd, PCData{
    //        .Model          = viewProj * instance.Transform,
    //        .VertexBuffer   = *drawable.VertexBuffer.Address,
    //        .ObjectId       = instance.ObjectId,
    //        .MaterialIdx    = drawable.MaterialIdx,
    //    });
    //    // clang-format on
    //};
    //
    //DrawStats stats;
    //
    //mIndexDataManager.BindIndexBuffer(cmd);
    //
    //DrawOpaque(cmd, viewProj, instanceCallback, stats);
    //DrawMasked(cmd, viewProj, instanceCallback, stats);
    //DrawBlended(cmd, viewProj, instanceCallback, stats);
}

template <typename InstanceFn>
void BindlessPbrRenderer::DrawAllInstancesFrustumCulled(
    VkCommandBuffer cmd, Drawable &drawable, glm::mat4 viewProj, InstanceFn instanceCallback, DrawStats &stats
)
{
    using namespace std::views;

    // If there are no instances to draw, bail before binding anything.
    if (drawable.EarlyBail(viewProj))
        return;

    // Bind drawable geometry buffers:
    // drawable.BindGeometryBuffers(cmd);

    // Push per-instance data and issue draw commands:
    for (auto [idx, instance] : enumerate(drawable.Instances))
    {
        // Do frustum culling:
        if (!drawable.IsVisible(viewProj, idx))
            continue;

        // Callback for per-instance binds:
        instanceCallback(cmd, drawable, instance);

        drawable.Draw(cmd);

        stats.NumDraws++;
        stats.NumIdx += drawable.IndexCount;
    }

    stats.NumBinds += 3;
}

void BindlessPbrRenderer::DrawIndirect(VkCommandBuffer cmd, IndirectBuffers &buffers)
{
    vkCmdDrawIndexedIndirectCount(
        cmd, 
        buffers.Draw.Handle, 
        offsetof(PerDrawData, Command), 
        buffers.Count.Handle, 
        0,
        InstanceBufferCapacity,
        sizeof(PerDrawData)
    );
}


void BindlessPbrRenderer::DrawOpaque(VkCommandBuffer cmd)
{
    vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);

    DrawIndirect(cmd, *mIndirectBuffersOpaque);
}

void BindlessPbrRenderer::DrawMasked(VkCommandBuffer cmd)
{
    vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);

    DrawIndirect(cmd, *mIndirectBuffersMasked);
}

void BindlessPbrRenderer::DrawBlended(VkCommandBuffer cmd)
{
    vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);

    DrawIndirect(cmd, *mIndirectBuffersBlended);
}

void BindlessPbrRenderer::LoadScene(const Scene &scene)
{
    if (scene.FullReloadRequested())
    {
        mDrawables.clear();
        mMaterials.clear();
        mTextures.clear();
    }

    if (scene.UpdateMeshesRequested())
        LoadMeshes(scene);

    if (scene.UpdateImagesRequested())
        LoadImages(scene);

    if (scene.UpdateMaterialsRequested())
        LoadMaterials(scene);

    if (scene.UpdateMeshMaterialsRequested())
        LoadMeshMaterials(scene);

    if (scene.UpdateObjectsRequested())
        LoadObjects(scene);

    if (scene.UpdateEnvironmentRequested())
        mEnvHandler->LoadEnvironment(scene);
}

void BindlessPbrRenderer::LoadMeshes(const Scene &scene)
{
    using namespace std::views;

    for (const auto &[meshKey, mesh] : scene.Meshes)
    {
        for (const auto [primIdx, prim] : enumerate(mesh.Primitives))
        {
            auto drawableKey = DrawableKey{meshKey, primIdx};

            // Already imported:
            if (mDrawables.contains(drawableKey))
                continue;

            // Wrong layout - skip:
            if (prim.Data.Layout != mGeometryLayout)
                continue;

            // Create new drawable:
            const auto debugName = mesh.Name + std::to_string(primIdx);

            Drawable drawable{mCtx, mIndexDataManager, prim, debugName};

            mDrawables.try_emplace(drawableKey, std::move(drawable));
        }
    }

    // Prune orphaned drawables:
    std::erase_if(mDrawables, [&](auto &item) {
        auto &[key, _drawable] = item;

        auto meshKey = key.first;
        bool erase   = scene.Meshes.count(meshKey) == 0;

        return erase;
    });
}

void BindlessPbrRenderer::LoadImages(const Scene &scene)
{
    for (auto &[key, imgData] : scene.Images)
    {
        const bool alreadyLoaded = mTextures.contains(key);

        if (alreadyLoaded && imgData.IsUpToDate)
            continue;

        mTextures.insert_or_assign(key, Texture::FromData(mCtx, "MaterialTexture", imgData));
        imgData.IsUpToDate = true;
    }

    // Prune orphaned textures:
    std::erase_if(mTextures, [&](const auto &item) {
        auto &key   = item.first;
        bool  erase = scene.Images.count(key) == 0;

        return erase;
    });

    // Update the bindless descriptor texture array:
    // TODO: Currently just mapping SceneKey -> gpu array index
    // continuously. If the keys get fragmented and discontigous
    // this will be baaad.
    // TODO: Currently just emits one-element writes. They
    // should really be coalesced into contiguous ranges.
    using namespace Descriptor::Write;

    for (auto &[key, texture] : mTextures)
    {
        constexpr uint32_t NUM_DEFAULT_TEXTURES = 3;

        auto offset = static_cast<uint32_t>(key) + NUM_DEFAULT_TEXTURES;

        // clang-format off
        Descriptor::Update(mCtx, mMaterialDescriptorSet, {
            {.Binding = 1, .Data = CombinedSamplers(texture.View, mMaterialSampler), .Offset = offset},
        });
        // clang-format on
    }
}

void BindlessPbrRenderer::LoadMaterials(const Scene &scene)
{
    auto GetTextureIdx = [&](std::optional<SceneKey> opt, int32_t def) -> int32_t {
        if (opt.has_value())
        {
            // TODO: This "+3" mapping of key to index really needs to be pulled out
            // to a common reusable function...
            if (mTextures.contains(*opt))
                return static_cast<int32_t>(*opt) + 3;
        }
        return def;
    };

    // TODO: Just doing one huge update write.
    // Should find minimal set of contiguous ranges
    // over only those materials that need update.

    std::vector<MaterialData> materialData{};

    for (auto &[key, sceneMat] : scene.Materials)
    {
        // TODO: Naive mapping key->index. Same problem as with textures.
        auto idx = static_cast<size_t>(key);

        size_t size = std::max(materialData.size(), idx + 1);

        materialData.resize(size);

        materialData[idx] = MaterialData{
            .IdxAlbedo        = GetTextureIdx(sceneMat.Albedo, 0),
            .IdxRoughness     = GetTextureIdx(sceneMat.Roughness, 1),
            .IdxNormal        = GetTextureIdx(sceneMat.Normal, 2),
            .DoubleSided      = sceneMat.DoubleSided,
            .AlphaCutoff      = sceneMat.AlphaCutoff,
            .AlphaMode        = sceneMat.AlphaMode,
            .TranslucentColor = glm::vec4(0.0f),
        };

        if (auto color = sceneMat.TranslucentColor)
            materialData[idx].TranslucentColor = glm::vec4(*color, 1.0f);
    }

    VkDeviceSize byteSize = sizeof(MaterialData) * materialData.size();

    auto stagingInfo = Buffer::ThinInfo{
        .Name = "BindlessPBRMaterialUpdateStagingBuffer",
        .Size = byteSize,
    };

    auto stagingBuffer = Buffer::MakeStaging(mCtx, stagingInfo);

    // TODO: Doing copy of all collected data... Could probably be done in-place the first time.
    stagingBuffer.Upload(materialData.data(), byteSize);

    mCtx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) {
        Buffer::CopyContents(cmd, stagingBuffer, *mMaterialSSBO, byteSize);
    });
}

void BindlessPbrRenderer::LoadMeshMaterials(const Scene &scene)
{
    using namespace std::views;

    mOpaqueDrawableKeys.clear();
    mMaskedDrawableKeys.clear();
    mBlendedDrawableKeys.clear();

    for (const auto &[meshKey, mesh] : scene.Meshes)
    {
        for (const auto [primIdx, prim] : enumerate(mesh.Primitives))
        {
            if (!prim.Material.has_value())
            {
                continue;
            }

            auto drawableKey = DrawableKey{meshKey, primIdx};

            if (!mDrawables.contains(drawableKey))
            {
                continue;
            }

            auto matKey = *prim.Material;

            auto &drawable = mDrawables.at(drawableKey);
            auto &mat      = scene.Materials.at(matKey);

            drawable.MaterialIdx = static_cast<int32_t>(matKey);

            if (mat.AlphaMode == MaterialAlphaMode::Blend)
            {
                mBlendedDrawableKeys.push_back(drawableKey);
            }
            else
            {
                if (mat.DoubleSided)
                    mMaskedDrawableKeys.push_back(drawableKey);
                else
                    mOpaqueDrawableKeys.push_back(drawableKey);
            }
        }
    }

    UpdatePrimitiveBuffers();
}

void BindlessPbrRenderer::LoadObjects(const Scene &scene)
{
    using namespace std::views;

    // Update scene bounding box:
    mSceneAABB = scene.TotalAABB;

    // Load all object transforms and build object index cache:
    mObjectCache.clear();

    for (auto &[_, drawable] : mDrawables)
        drawable.Instances.clear();

    for (const auto &[objKey, obj] : scene.Objects)
    {
        if (!obj.Mesh.has_value())
            continue;

        auto meshKey = *obj.Mesh;

        for (const auto [primIdx, prim] : enumerate(scene.Meshes.at(meshKey).Primitives))
        {
            auto drawableKey = DrawableKey{meshKey, primIdx};

            if (!mDrawables.contains(drawableKey))
            {
                continue;
            }

            auto &drawable = mDrawables.at(drawableKey);

            auto &list = mObjectCache[objKey];
            list.emplace_back(drawableKey, drawable.Instances.size());

            drawable.Instances.emplace_back(objKey, obj.Transform);
        }
    }

    UpdateInstanceBuffers();
}

void BindlessPbrRenderer::UpdatePrimitiveBuffers()
{
    auto UpdateBuffer = [&](std::vector<DrawableKey> &drawableKeys, Buffer &buffer){
        if (drawableKeys.empty())
            return;

        // NOTE: Two data copies due to staging buffer.
        std::vector<PerPrimitiveData> data{};
        data.reserve(drawableKeys.size());

        for (auto key : drawableKeys)
        {
            auto &drawable = mDrawables.at(key);

            data.push_back(PerPrimitiveData{
                .BBoxCenter          = drawable.Bbox.Center,
                .FirstIndex          = drawable.FirstIndex,
                .BBoxExtent          = drawable.Bbox.Extent,
                .IndexCount          = drawable.IndexCount,
                .VertexBufferAddress = *drawable.VertexBuffer.Address,
                .MaterialIdx         = drawable.MaterialIdx,
                .Padding             = 0,
            });
        }

        Buffer::ThinInfo info{
            .Name = "BindlessPBRPrimitiveStagingBuffer",
            .Size = sizeof(PerPrimitiveData) * data.size(),
        };
        Buffer stagingBuffer = Buffer::MakeStaging(mCtx, info);

        stagingBuffer.Upload(data.data(), info.Size);

        mCtx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) {
            Buffer::CopyContents(cmd, stagingBuffer, buffer, info.Size, 0);
        });
    };


    UpdateBuffer(mOpaqueDrawableKeys, *mPrimitiveBufferOpaque);
    UpdateBuffer(mMaskedDrawableKeys, *mPrimitiveBufferMasked);
    UpdateBuffer(mBlendedDrawableKeys, *mPrimitiveBufferBlended);
}

void BindlessPbrRenderer::UpdateInstanceBuffers()
{
    auto UpdateBuffer = [&](std::vector<DrawableKey> &drawableKeys, Buffer &buffer, int32_t &count){
        using namespace std::views;
        
        std::vector<PerInstanceData> data{};
        
        for (auto [idx, key] : enumerate(drawableKeys))
        {
            auto &drawable = mDrawables.at(key);

            for (auto& instance : drawable.Instances)
            {
                data.push_back(PerInstanceData{
                    .Transform    = instance.Transform,
                    .PrimitiveIdx = static_cast<uint32_t>(idx),
                    .Padding      = {0,0,0},
                });
            }
        }

        count = static_cast<int32_t>(data.size());

        if (data.empty())
            return;

        Buffer::ThinInfo info{
            .Name = "BindlessPBRInstanceStagingBuffer",
            .Size = sizeof(PerInstanceData) * data.size(),
        };
        Buffer stagingBuffer = Buffer::MakeStaging(mCtx, info);

        stagingBuffer.Upload(data.data(), info.Size);

        mCtx.ImmediateSubmitGraphics([&](VkCommandBuffer cmd) {
            Buffer::CopyContents(cmd, stagingBuffer, buffer, info.Size, 0);
        });
    };

    UpdateBuffer(mOpaqueDrawableKeys, *mInstanceBufferOpaque, mInstanceCountOpaque);
    UpdateBuffer(mMaskedDrawableKeys, *mInstanceBufferMasked, mInstanceCountMasked);
    UpdateBuffer(mBlendedDrawableKeys, *mInstanceBufferBlended, mInstanceCountBlended);
}