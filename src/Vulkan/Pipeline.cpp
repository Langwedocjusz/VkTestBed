#include "Pipeline.h"
#include "Pch.h"

#include "Descriptor.h"
#include "Shader.h"
#include "Vassert.h"
#include "VertexLayout.h"
#include "VkUtils.h"

#include "VulkanContext.h"
#include "volk.h"

#include <algorithm>
#include <iostream>
#include <ranges>
#include <utility>
#include <variant>

// Needed to make the subsequent composite operator compile:
[[maybe_unused]] static bool operator==(
    const VkDescriptorSetLayoutBinding &lhs, const VkDescriptorSetLayoutBinding &rhs
)
{
    return (lhs.binding == rhs.binding) && (lhs.descriptorCount == rhs.descriptorCount) &&
           (lhs.descriptorType == rhs.descriptorType) && (lhs.stageFlags == rhs.stageFlags);
}

static bool operator==(const PipelineLayoutInfo &lhs, const PipelineLayoutInfo &rhs)
{
    const bool bindingsMatch = lhs.DescriptorBindings == rhs.DescriptorBindings;
    const bool pushSizeMatch = lhs.PushConstantSize == rhs.PushConstantSize;

    return bindingsMatch && pushSizeMatch;
}

bool operator==(const VkStencilOpState &lhs, const VkStencilOpState &rhs)
{
    bool ret = true;
    ret      = ret || lhs.failOp == rhs.failOp;
    ret      = ret || lhs.passOp == rhs.passOp;
    ret      = ret || lhs.depthFailOp == rhs.depthFailOp;
    ret      = ret || lhs.compareOp == rhs.compareOp;
    ret      = ret || lhs.compareMask == rhs.compareMask;
    ret      = ret || lhs.writeMask == rhs.writeMask;
    ret      = ret || lhs.reference == rhs.reference;

    return ret;
}

// === Graphics Pipeline Implementation: =======================================

GraphicsPipeline::GraphicsPipeline(VulkanContext &ctx)
    : mCtx(ctx)
{
}

GraphicsPipeline::~GraphicsPipeline()
{
    for (auto [idx, layout] : DescriptorLayouts)
    {
        vkDestroyDescriptorSetLayout(mCtx.Device, layout, nullptr);
    }

    if (Handle != VK_NULL_HANDLE)
        vkDestroyPipeline(mCtx.Device, Handle, nullptr);

    if (Layout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(mCtx.Device, Layout, nullptr);
}

GraphicsPipeline::GraphicsPipeline(GraphicsPipeline &&other) noexcept
    : Handle(std::exchange(other.Handle, VK_NULL_HANDLE))
    , Layout(std::exchange(other.Layout, VK_NULL_HANDLE))
    , LayoutInfo(std::exchange(other.LayoutInfo, {}))
    , DescriptorLayouts(std::exchange(other.DescriptorLayouts, {}))
    , DescriptorSets(std::exchange(other.DescriptorSets, {}))
    , mCtx(other.mCtx)
{
}

GraphicsPipeline &GraphicsPipeline::operator=(GraphicsPipeline &&other) noexcept
{
    if (this != &other)
    {
        std::swap(Handle, other.Handle);
        std::swap(Layout, other.Layout);
        std::swap(LayoutInfo, other.LayoutInfo);
        std::swap(DescriptorLayouts, other.DescriptorLayouts);
        std::swap(DescriptorSets, other.DescriptorSets);
    }

    return *this;
}

void GraphicsPipeline::Bind(VkCommandBuffer cmd)
{
    vkCmdBindPipeline(cmd, BindPoint, Handle);
}

void GraphicsPipeline::BindDescriptorSet(VkCommandBuffer cmd, VkDescriptorSet set, uint32_t setIdx)
{
    vkCmdBindDescriptorSets(cmd, BindPoint, Layout, setIdx, 1, &set, 0, nullptr);
}

void GraphicsPipeline::BindDescriptorSets(VkCommandBuffer cmd, std::span<VkDescriptorSet> sets, uint32_t startIdx)
{
    vkCmdBindDescriptorSets(
        cmd, BindPoint, Layout, startIdx, static_cast<uint32_t>(sets.size()), sets.data(), 0, nullptr
    );
}

void GraphicsPipeline::AllocateReflectedSets(VulkanContext &ctx, VkDescriptorPool pool)
{
    // Should only be called once (unless pool gets destroyed... need to think more...):
    vassert(DescriptorSets.empty());

    for (auto [binding, layout] : DescriptorLayouts)
    {
        DescriptorSets[binding] = Descriptor::Allocate(ctx, pool, layout);
    }
}

void GraphicsPipeline::BindReflectedSets(VkCommandBuffer cmd)
{
    for (auto &[binding, set] : DescriptorSets)
    {
        vkCmdBindDescriptorSets(cmd, BindPoint, Layout, binding, 1, &set, 0, nullptr);
    }
}

// Some helper forward declarations:
static bool AppendBindingInfo(
    std::map<uint32_t, std::vector<VkDescriptorSetLayoutBinding>> &out,
    const BindingInfo                                             &info,
    VkShaderStageFlags                                             stageFlags
);

static std::vector<VkDescriptorSetLayout> BuildLayoutList(
    const std::map<uint32_t, VkDescriptorSetLayout> &layouts,
    const std::map<uint32_t, VkDescriptorSetLayout> &layoutOverrides
);

void GraphicsPipeline::Rebuild(ShaderManager &shaderManager, GraphicPipelineConfig &&newCfg)
{
    bool sameConfig = mConfig.has_value() && (*mConfig == newCfg);

    // Collect shader stages and pipeline layouts from reflection.
    // At the same time check if bytecode change since last build.
    PipelineLayoutInfo currentInfo{};
    int32_t            currentVertGeneration{};
    int32_t            currentFragGeneration{};

    std::vector<VkPipelineShaderStageCreateInfo> shaderStages{};

    if (newCfg.VertexSource)
    {
        auto info = shaderManager.Get(*newCfg.VertexSource, VK_SHADER_STAGE_VERTEX_BIT);

        shaderStages.push_back(info.PipelineCreation);

        currentVertGeneration = info.Generation;

        if (auto size = info.Reflection.PushConstantsSize)
        {
            currentInfo.PushConstantSize = std::max(currentInfo.PushConstantSize, *size);
        }

        for (auto bindingInfo : info.Reflection.Bindings)
        {
            bool ok = AppendBindingInfo(currentInfo.DescriptorBindings, bindingInfo, VK_SHADER_STAGE_VERTEX_BIT);

            if (!ok)
            {
                std::cerr << "Inconsistent binding information in pipeline " << newCfg.DebugName << '\n';
            }
        }
    }

    if (newCfg.FragmentSource)
    {
        auto info = shaderManager.Get(*newCfg.FragmentSource, VK_SHADER_STAGE_FRAGMENT_BIT);

        shaderStages.push_back(info.PipelineCreation);

        currentFragGeneration = info.Generation;

        if (auto size = info.Reflection.PushConstantsSize)
        {
            currentInfo.PushConstantSize = std::max(currentInfo.PushConstantSize, *size);
        }

        for (auto bindingInfo : info.Reflection.Bindings)
        {
            bool ok = AppendBindingInfo(currentInfo.DescriptorBindings, bindingInfo, VK_SHADER_STAGE_FRAGMENT_BIT);

            if (!ok)
            {
                std::cerr << "Inconsistent binding information in pipeline " << newCfg.DebugName << '\n';
            }
        }
    }

    // If both code and config are the same we can safely bail out:
    bool sameCode = (currentVertGeneration == mVertGeneration) && (currentFragGeneration == mFragGeneration);

    if (sameConfig && sameCode)
    {
        for (auto &shaderInfo : shaderStages)
        {
            vkDestroyShaderModule(mCtx.Device, shaderInfo.module, nullptr);
        }

        return;
    }

    // Prune reflected bindings based on overrides:
    for (auto [key, _val] : newCfg.DescriptorOverrides)
    {
        currentInfo.DescriptorBindings.erase(key);
    }

    // Check if first rebuild and handle reflected descriptors accordingly:
    if (mFirstRebuild)
    {
        // Allocate reflected descriptor set layouts once:
        for (auto &[idx, bindings] : currentInfo.DescriptorBindings)
        {
            auto name = newCfg.DebugName + "ReflectedLayout" + std::to_string(idx);

            DescriptorLayouts[idx] = Descriptor::BuildLayout(mCtx, bindings, name);
        }

        mFirstRebuild = false;
    }
    else
    {
        // If layouts don't match - bail and log the error:
        if (LayoutInfo != currentInfo)
        {
            std::cerr << "Cannot rebuild pipeline " << newCfg.DebugName << " layouts don't match." << '\n';

            for (auto &shaderInfo : shaderStages)
            {
                vkDestroyShaderModule(mCtx.Device, shaderInfo.module, nullptr);
            }

            return;
        }

        // Otherwise - Destroy old handles, we will now replace them:
        vkDestroyPipeline(mCtx.Device, Handle, nullptr);
        vkDestroyPipelineLayout(mCtx.Device, Layout, nullptr);
    }

    // We are doing the rebuild - store current informations:
    {
        mConfig         = std::move(newCfg);
        mVertGeneration = currentVertGeneration;
        mFragGeneration = currentFragGeneration;
        LayoutInfo      = currentInfo;
    }

    // At this point config is already in the structure so we can use it
    // and newCfg is moved-from so we can't:
    auto &cfg = *mConfig;

    // (Re)Create the pipeline layout:
    {
        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType                      = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;

        // Fill in Push constant information:
        VkPushConstantRange pcRange{
            // TODO: may expose more granular control over this:
            .stageFlags = VK_SHADER_STAGE_ALL_GRAPHICS,
            .offset     = 0,
            .size       = currentInfo.PushConstantSize,
        };

        if (pcRange.size > 0)
        {
            pipelineLayoutInfo.pPushConstantRanges    = &pcRange;
            pipelineLayoutInfo.pushConstantRangeCount = 1;
        }

        auto layouts = BuildLayoutList(DescriptorLayouts, cfg.DescriptorOverrides);

        if (!layouts.empty())
        {
            pipelineLayoutInfo.setLayoutCount = static_cast<uint32_t>(layouts.size());
            pipelineLayoutInfo.pSetLayouts    = layouts.data();
        }

        auto res = vkCreatePipelineLayout(mCtx.Device, &pipelineLayoutInfo, nullptr, &Layout);

        vassert(res == VK_SUCCESS, "Failed to create a Graphics Pipeline Layout!");

        vkutils::SetDebugName(mCtx, VK_OBJECT_TYPE_PIPELINE_LAYOUT, Layout, cfg.DebugName);
    }

    // (Re)Create the pipeline:

    // Fill out all referenced vulkan structs:
    VkPipelineVertexInputStateCreateInfo   vertexInput          = {};
    VkPipelineInputAssemblyStateCreateInfo inputAssembly        = {};
    VkPipelineRasterizationStateCreateInfo raster               = {};
    VkPipelineMultisampleStateCreateInfo   multisample          = {};
    VkPipelineColorBlendAttachmentState    colorBlendAttachment = {};
    VkPipelineColorBlendStateCreateInfo    colorBlend           = {};
    VkPipelineDepthStencilStateCreateInfo  depthStencil         = {};

    VkVertexInputBindingDescription                mBindingDescription    = {};
    std::vector<VkVertexInputAttributeDescription> mAttributeDescriptions = {};

    // Default values:
    {
        vertexInput.sType   = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        raster.sType        = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        multisample.sType   = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        colorBlend.sType    = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        depthStencil.sType  = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

        colorBlendAttachment.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        colorBlendAttachment.blendEnable = VK_FALSE;

        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments    = &colorBlendAttachment;

        depthStencil.depthTestEnable   = VK_FALSE;
        depthStencil.stencilTestEnable = VK_FALSE;

        // Things that are hardcoded for now:
        inputAssembly.primitiveRestartEnable = VK_FALSE;

        raster.depthClampEnable        = VK_FALSE;
        raster.depthBiasEnable         = VK_FALSE;
        raster.rasterizerDiscardEnable = VK_FALSE;
        raster.lineWidth               = 1.0f;

        multisample.sampleShadingEnable  = VK_FALSE;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    }

    // Overrides based on the config:
    {
        inputAssembly.topology = cfg.Topology;

        raster.polygonMode = cfg.PolygonMode;
        raster.cullMode    = cfg.CullMode;
        raster.frontFace   = cfg.FrontFace;

        multisample.rasterizationSamples = cfg.SampleCount;

        if (cfg.VertexInput)
        {
            auto &input = *cfg.VertexInput;

            vassert(
                std::holds_alternative<Vertex::PushLayout>(input.Layout),
                "Pipeline vertex input can only be used with push layouts."
            );

            // Extract binding and attribute descriptions:
            auto &pushLayout = std::get<Vertex::PushLayout>(input.Layout);

            mBindingDescription    = Vertex::GetBindingDescription(pushLayout, input.Binding, input.InputRate);
            mAttributeDescriptions = Vertex::GetAttributeDescriptions(pushLayout);

            // Update pointers in final vertex input struct:
            vertexInput.vertexBindingDescriptionCount = 1;
            vertexInput.pVertexBindingDescriptions    = &mBindingDescription;

            vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(mAttributeDescriptions.size());
            vertexInput.pVertexAttributeDescriptions    = mAttributeDescriptions.data();
        }

        if (cfg.DepthTest)
        {
            depthStencil.depthTestEnable  = VK_TRUE;
            depthStencil.depthCompareOp   = cfg.DepthCompareOp;
            depthStencil.depthWriteEnable = cfg.DepthWrite ? VK_TRUE : VK_FALSE;

            // Hardcoded for now:
            depthStencil.depthBoundsTestEnable = VK_FALSE;
            depthStencil.minDepthBounds        = 0.0f;
            depthStencil.maxDepthBounds        = 1.0f;
        }

        if (cfg.StencilTest)
        {
            depthStencil.stencilTestEnable = VK_TRUE;
            depthStencil.front             = cfg.StencilFront;
            depthStencil.back              = cfg.StencilBack;
        }

        if (cfg.Blending)
        {
            colorBlendAttachment.blendEnable = VK_TRUE;

            colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                  VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            colorBlendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
            colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

            colorBlendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
            colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;

            colorBlend.logicOpEnable     = VK_FALSE;
            colorBlend.logicOp           = VK_LOGIC_OP_COPY;
            colorBlend.attachmentCount   = 1;
            colorBlend.pAttachments      = &colorBlendAttachment;
            colorBlend.blendConstants[0] = 0.0f;
            colorBlend.blendConstants[1] = 0.0f;
            colorBlend.blendConstants[2] = 0.0f;
            colorBlend.blendConstants[3] = 0.0f;
        }
    }

    // Fill in dynamic state info:
    VkViewport viewport{};
    viewport.x        = 0.0f;
    viewport.y        = 0.0f;
    viewport.width    = static_cast<float>(mCtx.ActiveSwapchain->Extent.width);
    viewport.height   = static_cast<float>(mCtx.ActiveSwapchain->Extent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;

    VkRect2D scissor = {};
    scissor.offset   = {0, 0};
    scissor.extent   = mCtx.ActiveSwapchain->Extent;

    VkPipelineViewportStateCreateInfo viewport_state{};
    viewport_state.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport_state.viewportCount = 1;
    viewport_state.pViewports    = &viewport;
    viewport_state.scissorCount  = 1;
    viewport_state.pScissors     = &scissor;

    // For graphics pipelines hardcoding VK_DYNAMIC_STATE_VIEWPORT and VK_DYNAMIC_STATE_SCISSOR to always be in:
    auto dynStatesSet = cfg.DynamicState;
    dynStatesSet.insert(VK_DYNAMIC_STATE_VIEWPORT);
    dynStatesSet.insert(VK_DYNAMIC_STATE_SCISSOR);

    std::vector<VkDynamicState> dynStatesVec(dynStatesSet.begin(), dynStatesSet.end());

    VkPipelineDynamicStateCreateInfo dynamicInfo{};
    dynamicInfo.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicInfo.dynamicStateCount = static_cast<uint32_t>(dynStatesVec.size());
    dynamicInfo.pDynamicStates    = dynStatesVec.data();

    // Pipeline creation
    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount          = static_cast<uint32_t>(shaderStages.size());
    pipelineInfo.pStages             = shaderStages.data();
    pipelineInfo.pVertexInputState   = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState      = &viewport_state;
    pipelineInfo.pRasterizationState = &raster;
    pipelineInfo.pMultisampleState   = &multisample;
    pipelineInfo.pColorBlendState    = &colorBlend;
    pipelineInfo.pDepthStencilState  = &depthStencil;
    pipelineInfo.pDynamicState       = &dynamicInfo;
    pipelineInfo.layout              = Layout;
    pipelineInfo.subpass             = 0;
    pipelineInfo.basePipelineHandle  = VK_NULL_HANDLE;

    // Vulkan 1.3 Dynamic Rendering:
    // New info struct:
    VkPipelineRenderingCreateInfo pipelineRenderingCreateInfo{};
    pipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;

    //  Chain into the pipeline create info
    pipelineInfo.pNext = &pipelineRenderingCreateInfo;

    if (cfg.ColorFormat.has_value())
    {
        pipelineRenderingCreateInfo.colorAttachmentCount    = 1;
        pipelineRenderingCreateInfo.pColorAttachmentFormats = &cfg.ColorFormat.value();
    }

    if (cfg.DepthFormat.has_value())
    {
        pipelineRenderingCreateInfo.depthAttachmentFormat = cfg.DepthFormat.value();
    }

    if (cfg.StencilFormat.has_value())
    {
        pipelineRenderingCreateInfo.stencilAttachmentFormat = cfg.StencilFormat.value();
    }

    if (cfg.DepthFormat.has_value() && cfg.StencilFormat.has_value())
    {
        vassert(*cfg.DepthFormat == *cfg.StencilFormat, "Depth and stencil formats should be the same!");
    }

    {
        auto res = vkCreateGraphicsPipelines(mCtx.Device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &Handle);

        vassert(res == VK_SUCCESS, "Failed to create a Graphics Pipeline!");
    }

    vkutils::SetDebugName(mCtx, VK_OBJECT_TYPE_PIPELINE, Handle, cfg.DebugName);

    // Free temporary resources:
    for (auto &shaderInfo : shaderStages)
    {
        vkDestroyShaderModule(mCtx.Device, shaderInfo.module, nullptr);
    }
}

// === Compute Pipeline Implementation: =======================================

ComputePipeline::ComputePipeline(VulkanContext &ctx)
    : mCtx(ctx)
{
}

ComputePipeline::~ComputePipeline()
{
    for (auto [idx, layout] : DescriptorLayouts)
    {
        vkDestroyDescriptorSetLayout(mCtx.Device, layout, nullptr);
    }

    if (Handle != VK_NULL_HANDLE)
        vkDestroyPipeline(mCtx.Device, Handle, nullptr);

    if (Layout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(mCtx.Device, Layout, nullptr);
}

ComputePipeline::ComputePipeline(ComputePipeline &&other) noexcept
    : Handle(std::exchange(other.Handle, VK_NULL_HANDLE))
    , Layout(std::exchange(other.Layout, VK_NULL_HANDLE))
    , LayoutInfo(std::exchange(other.LayoutInfo, {}))
    , DescriptorLayouts(std::exchange(other.DescriptorLayouts, {}))
    , DescriptorSets(std::exchange(other.DescriptorSets, {}))
    , LocalSize(other.LocalSize)
    , mCtx(other.mCtx)
{
}

ComputePipeline &ComputePipeline::operator=(ComputePipeline &&other) noexcept
{
    if (this != &other)
    {
        std::swap(Handle, other.Handle);
        std::swap(Layout, other.Layout);
        std::swap(LayoutInfo, other.LayoutInfo);
        std::swap(DescriptorLayouts, other.DescriptorLayouts);
        std::swap(DescriptorSets, other.DescriptorSets);
        std::swap(LocalSize, other.LocalSize);
    }

    return *this;
}

void ComputePipeline::Bind(VkCommandBuffer cmd)
{
    vkCmdBindPipeline(cmd, BindPoint, Handle);
}

void ComputePipeline::BindDescriptorSet(VkCommandBuffer cmd, VkDescriptorSet set, uint32_t setIdx)
{
    vkCmdBindDescriptorSets(cmd, BindPoint, Layout, setIdx, 1, &set, 0, nullptr);
}

void ComputePipeline::BindDescriptorSets(VkCommandBuffer cmd, std::span<VkDescriptorSet> sets, uint32_t startIdx)
{
    vkCmdBindDescriptorSets(
        cmd, BindPoint, Layout, startIdx, static_cast<uint32_t>(sets.size()), sets.data(), 0, nullptr
    );
}

void ComputePipeline::AllocateReflectedSets(VulkanContext &ctx, VkDescriptorPool pool)
{
    // Should only be called once (unless pool gets destroyed... need to think more...):
    vassert(DescriptorSets.empty());

    for (auto [binding, layout] : DescriptorLayouts)
    {
        DescriptorSets[binding] = Descriptor::Allocate(ctx, pool, layout);
    }
}

void ComputePipeline::BindReflectedSets(VkCommandBuffer cmd)
{
    for (auto &[binding, set] : DescriptorSets)
    {
        vkCmdBindDescriptorSets(cmd, BindPoint, Layout, binding, 1, &set, 0, nullptr);
    }
}

void ComputePipeline::Dispatch(VkCommandBuffer cmd, uint32_t sizeX, uint32_t sizeY, uint32_t sizeZ)
{
    uint32_t dispCountX = (sizeX + LocalSize[0] - 1) / LocalSize[0];
    uint32_t dispCountY = (sizeY + LocalSize[1] - 1) / LocalSize[1];
    uint32_t dispCountZ = (sizeZ + LocalSize[2] - 1) / LocalSize[2];

    vkCmdDispatch(cmd, dispCountX, dispCountY, dispCountZ);
}

void ComputePipeline::Rebuild(ShaderManager &shaderManager, ComputePipelineConfig &&newCfg)
{
    bool sameConfig = mConfig.has_value() && (*mConfig == newCfg);

    // Collect shader stages and pipeline layouts from reflection.
    // At the same time check if bytecode change since last build.
    PipelineLayoutInfo      currentInfo{};
    int32_t                 currentGeneration{};
    std::array<uint32_t, 3> currentLocalSize{};

    VkPipelineShaderStageCreateInfo shaderStage{};

    {
        auto info = shaderManager.Get(newCfg.Source, VK_SHADER_STAGE_COMPUTE_BIT);

        shaderStage = info.PipelineCreation;

        currentGeneration = info.Generation;
        currentLocalSize  = *info.Reflection.LocalSize;

        if (auto size = info.Reflection.PushConstantsSize)
        {
            currentInfo.PushConstantSize = *size;
        }

        for (auto bindingInfo : info.Reflection.Bindings)
        {
            bool ok = AppendBindingInfo(currentInfo.DescriptorBindings, bindingInfo, VK_SHADER_STAGE_COMPUTE_BIT);

            if (!ok)
            {
                std::cerr << "Inconsistent binding information in pipeline " << newCfg.DebugName << '\n';
            }
        }
    }

    // If both code and config are the same we can safely bail out:
    bool sameCode = (currentGeneration == mGeneration);

    if (sameConfig && sameCode)
    {
        vkDestroyShaderModule(mCtx.Device, shaderStage.module, nullptr);
        return;
    }

    // Prune reflected bindings based on overrides:
    for (auto [key, _val] : newCfg.DescriptorOverrides)
    {
        currentInfo.DescriptorBindings.erase(key);
    }

    if (mFirstRebuild)
    {
        // Allocate reflected descriptor set layouts once:
        for (auto &[idx, bindings] : currentInfo.DescriptorBindings)
        {
            auto name = newCfg.DebugName + "ReflectedLayout" + std::to_string(idx);

            DescriptorLayouts[idx] = Descriptor::BuildLayout(mCtx, bindings, name);
        }

        mFirstRebuild = false;
    }
    else
    {
        // If layouts don't match - bail and log the error:
        if (LayoutInfo != currentInfo)
        {
            std::cerr << "Cannot rebuild pipeline " << newCfg.DebugName << " layouts don't match." << '\n';
            vkDestroyShaderModule(mCtx.Device, shaderStage.module, nullptr);
            return;
        }

        // Otherwise - Destroy old handles, we will now replace them:
        vkDestroyPipeline(mCtx.Device, Handle, nullptr);
        vkDestroyPipelineLayout(mCtx.Device, Layout, nullptr);
    }

    // We are doing the rebuild - store current informations:
    {
        mConfig     = std::move(newCfg);
        mGeneration = currentGeneration;
        LayoutInfo  = currentInfo;
        LocalSize   = currentLocalSize;
    }

    // At this point config is already in the structure so we can use it
    // and newCfg is moved-from so we can't:
    auto &cfg = *mConfig;

    // (Re)Create the pipeline layout:
    {
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;

        VkPushConstantRange pcRange{
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .offset     = 0,
            .size       = currentInfo.PushConstantSize,
        };

        if (pcRange.size > 0)
        {
            pipelineLayoutInfo.pPushConstantRanges    = &pcRange;
            pipelineLayoutInfo.pushConstantRangeCount = 1;
        }

        auto layouts = BuildLayoutList(DescriptorLayouts, cfg.DescriptorOverrides);

        if (!layouts.empty())
        {
            pipelineLayoutInfo.setLayoutCount = static_cast<uint32_t>(layouts.size());
            pipelineLayoutInfo.pSetLayouts    = layouts.data();
        }

        auto res = vkCreatePipelineLayout(mCtx.Device, &pipelineLayoutInfo, nullptr, &Layout);

        vassert(res == VK_SUCCESS, "Failed to create a Compute Pipeline Layout!");

        vkutils::SetDebugName(mCtx, VK_OBJECT_TYPE_PIPELINE_LAYOUT, Layout, cfg.DebugName);
    }

    // (Re)Create the pipeline:
    {
        VkComputePipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.layout = Layout;
        pipelineInfo.stage  = shaderStage;

        auto res = vkCreateComputePipelines(mCtx.Device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &Handle);

        vassert(res == VK_SUCCESS, "Failed to create a Compute Pipeline!");

        vkutils::SetDebugName(mCtx, VK_OBJECT_TYPE_PIPELINE, Handle, cfg.DebugName);
    }

    // Free temporary resources:
    vkDestroyShaderModule(mCtx.Device, shaderStage.module, nullptr);
}

// === Helper implementations: ==============================================

static bool AppendBindingInfo(
    std::map<uint32_t, std::vector<VkDescriptorSetLayoutBinding>> &out,
    const BindingInfo                                             &info,
    VkShaderStageFlags                                             stageFlags
)
{
    if (!out.contains(info.Set))
    {
        out[info.Set] = {};
    }

    auto &bindings = out.at(info.Set);

    auto it = std::ranges::find_if(bindings, [&](auto binding) { return binding.binding == info.Binding; });

    if (it == bindings.end())
    {
        bindings.push_back({
            .binding            = info.Binding,
            .descriptorType     = info.Type,
            .descriptorCount    = info.Count,
            .stageFlags         = stageFlags,
            .pImmutableSamplers = nullptr,
        });
    }
    else
    {
        auto &binding = *it;

        bool typeMatches  = binding.descriptorType == info.Type;
        bool countMatches = binding.descriptorCount == info.Count;

        if (!typeMatches || !countMatches)
        {
            return false;
        }

        binding.stageFlags = (binding.stageFlags | stageFlags);
    }

    return true;
};

static std::vector<VkDescriptorSetLayout> BuildLayoutList(
    const std::map<uint32_t, VkDescriptorSetLayout> &layouts,
    const std::map<uint32_t, VkDescriptorSetLayout> &layoutOverrides
)
{
    uint32_t maxSet  = 0;
    bool     anySets = false;

    for (auto &[key, _val] : layouts)
    {
        maxSet  = std::max(maxSet, key);
        anySets = true;
    }

    for (auto &[key, _val] : layoutOverrides)
    {
        maxSet  = std::max(maxSet, key);
        anySets = true;
    }

    if (!anySets)
    {
        return {};
    }

    std::vector<VkDescriptorSetLayout> ret(maxSet + 1);

    for (auto [i, layout] : std::ranges::views::enumerate(ret))
    {
        auto idx = static_cast<uint32_t>(i);

        if (layoutOverrides.contains(idx))
        {
            layout = layoutOverrides.at(idx);
        }
        else if (layouts.contains(idx))
        {
            layout = layouts.at(idx);
        }
    }

    return ret;
}
