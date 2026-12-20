#pragma once

#include "ShaderManager.h"
#include "VertexLayout.h"
#include "VulkanContext.h"

#include "volk.h"

#include <optional>
#include <set>
#include <span>
#include <vector>

bool operator==(const VkStencilOpState &lhs, const VkStencilOpState &rhs);

struct VertexInputInfo {
    Vertex::Layout    Layout;
    uint32_t          Binding;
    VkVertexInputRate InputRate;

    bool operator==(const VertexInputInfo &) const = default;
};

// NOTE: If vertex input is not set, vertex data can't be accessed the usual way
// in vertex shaders. This is actually the desired behaviour when doing
// vertex pulling or generating vertices on-the-fly in the shader itself.

struct GraphicPipelineConfig {
    std::string                               DebugName;
    std::optional<ShaderSource>               VertexSource        = std::nullopt;
    std::optional<ShaderSource>               FragmentSource      = std::nullopt;
    std::optional<VertexInputInfo>            VertexInput         = std::nullopt;
    VkPrimitiveTopology                       Topology            = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPolygonMode                             PolygonMode         = VK_POLYGON_MODE_FILL;
    VkCullModeFlags                           CullMode            = VK_CULL_MODE_BACK_BIT;
    VkFrontFace                               FrontFace           = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    std::optional<VkFormat>                   ColorFormat         = std::nullopt;
    std::optional<VkFormat>                   DepthFormat         = std::nullopt;
    std::optional<VkFormat>                   StencilFormat       = std::nullopt;
    bool                                      DepthTest           = false;
    bool                                      DepthWrite          = true;
    VkCompareOp                               DepthCompareOp      = VK_COMPARE_OP_LESS;
    bool                                      StencilTest         = false;
    VkStencilOpState                          StencilFront        = {};
    VkStencilOpState                          StencilBack         = {};
    bool                                      Blending            = false;
    VkSampleCountFlagBits                     SampleCount         = VK_SAMPLE_COUNT_1_BIT;
    std::set<VkDynamicState>                  DynamicState        = {};
    std::map<uint32_t, VkDescriptorSetLayout> DescriptorOverrides = {};

    bool operator==(const GraphicPipelineConfig &) const = default;
};

struct PipelineLayoutInfo {
    std::map<uint32_t, std::vector<VkDescriptorSetLayoutBinding>> DescriptorBindings;
    uint32_t                                                      PushConstantSize = 0;
};

// TODO: There is a lot of code duplication between two pipeline types.
// This could be easily refactored using a base class templated on the two constants.
// But that would require pulling the implementation code into the header.
// Need to think about this...

class GraphicsPipeline {
  public:
    GraphicsPipeline(VulkanContext &ctx);
    ~GraphicsPipeline();
    GraphicsPipeline(const GraphicsPipeline &)            = delete;
    GraphicsPipeline &operator=(const GraphicsPipeline &) = delete;
    GraphicsPipeline(GraphicsPipeline &&) noexcept;
    GraphicsPipeline &operator=(GraphicsPipeline &&) noexcept;

    void Rebuild(ShaderManager &shaderManager, GraphicPipelineConfig &&cfg);

    void Bind(VkCommandBuffer cmd);

    void AllocateReflectedSets(VulkanContext &ctx, VkDescriptorPool pool);
    void BindReflectedSets(VkCommandBuffer cmd);

    void BindDescriptorSet(VkCommandBuffer cmd, VkDescriptorSet set, uint32_t setIdx);
    void BindDescriptorSets(VkCommandBuffer cmd, std::span<VkDescriptorSet> sets, uint32_t startIdx);

    template <typename T>
    void PushConstants(VkCommandBuffer cmd, const T &data)
    {
        vkCmdPushConstants(cmd, Layout, PCStage, 0, sizeof(data), &data);
    }

  public:
    static constexpr VkPipelineBindPoint BindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    static constexpr VkShaderStageFlags  PCStage   = VK_SHADER_STAGE_ALL_GRAPHICS;

    VkPipeline         Handle     = VK_NULL_HANDLE;
    VkPipelineLayout   Layout     = VK_NULL_HANDLE;
    PipelineLayoutInfo LayoutInfo = {}; // TODO: This could be private?

    std::map<uint32_t, VkDescriptorSetLayout> DescriptorLayouts;
    std::map<uint32_t, VkDescriptorSet>       DescriptorSets;

  private:
    VulkanContext                       &mCtx;
    std::optional<GraphicPipelineConfig> mConfig         = std::nullopt;
    int32_t                              mVertGeneration = 0;
    int32_t                              mFragGeneration = 0;
    bool                                 mFirstRebuild   = true;
};

struct ComputePipelineConfig {
    std::string                               DebugName;
    ShaderSource                              Source;
    std::map<uint32_t, VkDescriptorSetLayout> DescriptorOverrides = {};

    bool operator==(const ComputePipelineConfig &) const = default;
};

class ComputePipeline {
  public:
    ComputePipeline(VulkanContext &ctx);
    ~ComputePipeline();
    ComputePipeline(const ComputePipeline &)            = delete;
    ComputePipeline &operator=(const ComputePipeline &) = delete;
    ComputePipeline(ComputePipeline &&) noexcept;
    ComputePipeline &operator=(ComputePipeline &&) noexcept;

    void Rebuild(ShaderManager &shaderManager, ComputePipelineConfig &&cfg);

    void Bind(VkCommandBuffer cmd);

    void AllocateReflectedSets(VulkanContext &ctx, VkDescriptorPool pool);
    void BindReflectedSets(VkCommandBuffer cmd);

    void BindDescriptorSet(VkCommandBuffer cmd, VkDescriptorSet set, uint32_t setIdx);
    void BindDescriptorSets(VkCommandBuffer cmd, std::span<VkDescriptorSet> sets, uint32_t startIdx);

    template <typename T>
    void PushConstants(VkCommandBuffer cmd, const T &data)
    {
        vkCmdPushConstants(cmd, Layout, PCStage, 0, sizeof(data), &data);
    }

    void Dispatch(VkCommandBuffer cmd, uint32_t sizeX = 1, uint32_t sizeY = 1, uint32_t sizeZ = 1);

  public:
    static constexpr VkPipelineBindPoint BindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
    static constexpr VkShaderStageFlags  PCStage   = VK_SHADER_STAGE_COMPUTE_BIT;

    VkPipeline         Handle     = VK_NULL_HANDLE;
    VkPipelineLayout   Layout     = VK_NULL_HANDLE;
    PipelineLayoutInfo LayoutInfo = {};

    std::map<uint32_t, VkDescriptorSetLayout> DescriptorLayouts;
    std::map<uint32_t, VkDescriptorSet>       DescriptorSets;

    std::array<uint32_t, 3> LocalSize = {0, 0, 0};

  private:
    VulkanContext                       &mCtx;
    std::optional<ComputePipelineConfig> mConfig       = std::nullopt;
    int32_t                              mGeneration   = 0;
    bool                                 mFirstRebuild = true;
};

