#pragma once

#include "AOHandler.h"
#include "DeletionQueue.h"
#include "DynamicUniformBuffer.h"
#include "EnvironmentHandler.h"
#include "GeometryData.h"
#include "Image.h"
#include "Pipeline.h"
#include "PostProcessor.h"
#include "Renderer.h"
#include "Scene.h"
#include "ShadowmapHandler.h"
#include "VertexLayout.h"
#include "VulkanContext.h"

class BindlessPbrRenderer final : public IRenderer {
  public:
    BindlessPbrRenderer(VulkanContext &ctx, ShaderManager &manager, FrameInfo &info, Camera &camera);
    ~BindlessPbrRenderer();

    void OnUpdate([[maybe_unused]] float deltaTime) override;
    void OnImGui() override;
    void OnRender([[maybe_unused]] std::optional<SceneKey> highlightedObj) override;

    Image &GetTargetImage() override
    {
        // return mRenderTarget.Img;
        return mPostProcessor->GetTargetImage();
    };

    void RecreateSwapchainResources() override;
    void RebuildPipelines() override;
    void LoadScene(const Scene &scene) override;
    void RenderObjectId(VkCommandBuffer cmd, float x, float y) override;

  private:
    struct DrawStats {
        uint32_t NumIdx   = 0;
        uint32_t NumDraws = 0;
        uint32_t NumBinds = 0;
    };

    struct MaterialData {
        int32_t           IdxAlbedo        = 0;
        int32_t           IdxRoughness     = 1;
        int32_t           IdxNormal        = 2;
        int32_t           DoubleSided      = 0;
        float             AlphaCutoff      = 0.5f;
        MaterialAlphaMode AlphaMode        = MaterialAlphaMode::Opaque;
        float             Pad0             = 0.0f;
        float             Pad1             = 0.0f;
        glm::vec4         TranslucentColor = glm::vec4(0.0f);
    };

    struct IndexRange{
        uint32_t First = 0;
        uint32_t Count = 0;
    };

    // TODO: Currenlty just basic arena.
    // Should move to a free-list based allocator.
    class IndexDataManager{
    public:
        IndexDataManager(VulkanContext &ctx, size_t count);
        ~IndexDataManager() = default;

        void BindIndexBuffer(VkCommandBuffer cmd);
        IndexRange AllocatePrimitive(const ScenePrimitive &prim);

    private:
        VulkanContext &mCtx;
        size_t         mIndexSize;
        Buffer         mIndexBuffer;
        uint32_t       mAllocatedCount;
    };

    struct Instance {
        SceneKey ObjectId;
        // This is used on BoundingBoxes to check visibility:
        glm::mat4 Transform;
        // This includes potential position range remapping,
        // dependent on used vertex compression, and is
        // only supplied to final drawing shaders:
        glm::mat4 TransformRaw;
    };

    class Drawable {
      public:
        Drawable(VulkanContext &ctx, IndexDataManager &manager, const ScenePrimitive &prim, const std::string &debugName);
        ~Drawable() = default;

        Drawable(const Drawable &)            = delete;
        Drawable &operator=(const Drawable &) = delete;
        Drawable(Drawable &&)                 = default;
        Drawable &operator=(Drawable &&)      = delete;

        bool EarlyBail(glm::mat4 viewProj);
        bool IsVisible(glm::mat4 viewProj, size_t instanceIdx);
        void Draw(VkCommandBuffer cmd);

      public:
        Buffer                VertexBuffer;
        uint32_t              VertexCount;
        uint32_t              IndexCount;
        uint32_t              FirstIndex;
        VkDeviceAddress       VertexAddress;
        AABB                  Bbox;
        int32_t               MaterialIdx;
        std::vector<Instance> Instances;
    };

    // Drawables correspond to mesh primitives
    // so DrawableKey is the pair (MeshKey, PrimitiveId)
    using DrawableKey = std::pair<SceneKey, size_t>;
    // Handle to specific instance, size_t is the transform index:
    using DrawableInstanceRef = std::pair<DrawableKey, size_t>;

  private:
    void RebuildOwnPipelines();

    void LoadMeshes(const Scene &scene);
    void LoadImages(const Scene &scene);
    void LoadMaterials(const Scene &scene);
    void LoadMeshMaterials(const Scene &scene);
    void LoadObjects(const Scene &scene);

    void ShadowPass(VkCommandBuffer cmd, DrawStats &stats);
    void Prepass(VkCommandBuffer cmd, DrawStats &stats);
    void MainPass(VkCommandBuffer cmd, DrawStats &stats);
    void OutlinePass(VkCommandBuffer cmd, SceneKey highlightedObj);

    [[nodiscard]] VkCompareOp GetMainCompareOp() const;
    void                      DisableBlending(VkCommandBuffer cmd);
    void                      EnableBlending(VkCommandBuffer cmd);

    template <typename InstanceFn>
    void DrawAllInstancesFrustumCulled(
        VkCommandBuffer cmd, Drawable &drawable, glm::mat4 viewProj, InstanceFn instanceCallback, DrawStats &stats
    );

    template <typename InstanceFn>
    void DrawOpaque(VkCommandBuffer cmd, glm::mat4 viewProj, InstanceFn instanceCallback, DrawStats &stats);

    template <typename InstanceFn>
    void DrawMasked(VkCommandBuffer cmd, glm::mat4 viewProj, InstanceFn instanceCallback, DrawStats &stats);

    template <typename InstanceFn>
    void DrawBlended(VkCommandBuffer cmd, glm::mat4 viewProj, InstanceFn instanceCallback, DrawStats &stats);

  private:
    // Various render targets:
    // TODO: Maybe use lower precision?
    static constexpr VkFormat RenderTargetFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat DepthStencilFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;

    std::optional<Texture> mRenderTargetMsaa;
    std::optional<Texture> mDepthStencilMsaa;

    std::optional<Texture> mRenderTarget;
    std::optional<Texture> mDepthStencilBuffer;

    VkImageView mDepthOnlyView;

    // Supported geometry specification:
    static constexpr VkIndexType IndexType = VK_INDEX_TYPE_UINT32;

    GeometryLayout mGeometryLayout{
        //.VertexLayout = Vertex::PullLayout::Naive,
        .VertexLayout = Vertex::PullLayout::Compressed,
        .IndexType    = IndexType,
    };

    // Some renderer settings:
    bool                  mEnablePrepass              = true;
    bool                  mEnableAO                   = true;
    bool                  mEnableAlphaToCoverage      = true;
    bool                  mEnableNormalMappingShadows = true;
    float                 mInternalResolutionScale    = 1.0f;
    VkSampleCountFlagBits mMultisample                = VK_SAMPLE_COUNT_4_BIT;

    // Graphics pipelines:
    GraphicsPipeline mZPrepassOpaquePipeline;
    GraphicsPipeline mZPrepassAlphaPipeline;
    GraphicsPipeline mMainPipeline;
    GraphicsPipeline mStencilPipeline;
    GraphicsPipeline mOutlinePipeline;
    GraphicsPipeline mObjectIdPipeline;

    // Dynamic uniform data including camera/lighting and more renderer settings:
    struct CamUBOData {
        glm::mat4 CameraViewProjection;
        glm::vec3 ViewPos;
        glm::vec3 ViewFront;
    } mCamUBOData;

    struct UBOData {
        ShadowmapHandler::Matrices   ShadowMatrices;
        ShadowmapHandler::Bounds     ShadowBounds;
        ShadowmapHandler::TexelSizes ShadowTexelSizes;
        float                        DirectionalFactor           = 5.0f;
        float                        EnvironmentFactor           = 0.1f;
        float                        EnvSaturation               = 1.3f;
        float                        ShadowBiasLight             = 0.2f;
        float                        ShadowBiasNormal            = 2.0f;
        int                          AOEnabled                   = 0;
        int                          NormalMappingShadowsEnabled = 0;
        int                          AlphaToCoverageEnabled      = 0;
        glm::vec2                    DrawExtent;
    } mUBOData;

    DynamicUniformBuffer mCamDynamicUBO;
    DynamicUniformBuffer mDynamicUBO;

    std::optional<DynamicDescriptorSet> mDynamicDS;

    // Auxiliary descriptor sets for other textures (ao, shadows):
    VkDescriptorPool mStaticDescriptorPool;

    VkDescriptorSetLayout mAuxDescriptorSetLayout;
    VkDescriptorSet       mAuxDescriptorSet;

    // (Global) Descriptor set for materials:
    VkDescriptorPool      mMaterialDescriptorPool;
    VkDescriptorSetLayout mMaterialDescriptorSetLayout;
    VkDescriptorSet       mMaterialDescriptorSet;

    // Material sampler:
    VkSampler mMaterialSampler;

    std::optional<Buffer> mMaterialSSBO;

    // Default material textures:
    std::optional<Texture> mDefaultAlbedo;
    std::optional<Texture> mDefaultRoughness;
    std::optional<Texture> mDefaultNormal;

    // Containers into which scene resources are loaded:
    std::map<SceneKey, Texture>     mTextures;
    std::map<SceneKey, int32_t>     mMaterials;
    std::map<DrawableKey, Drawable> mDrawables;

    IndexDataManager mIndexDataManager;

    // More granular drawable subset for various tasks:

    // NOTE: We currently make a simplifying assumption that:
    // 1) alpha mode opaque == single sided
    // 2) alpha mode mask   == double sided
    // 3) alpha mode bend   == single sided
    // In the future this will probably need to be relaxed to
    // allow all combinations of those settings.

    std::vector<DrawableKey> mOpaqueDrawableKeys;
    std::vector<DrawableKey> mMaskedDrawableKeys;
    std::vector<DrawableKey> mBlendedDrawableKeys;

    // Object whose outline should be drawn:
    std::optional<SceneKey> mLastHighlightedObjKey = std::nullopt;

    // Corresponding selection of drawable instances:
    std::vector<DrawableInstanceRef> mSelectedDrawableInstances;

    // Index cache for retrieving drawables and transform ids based on object key:
    std::map<SceneKey, std::vector<DrawableInstanceRef>> mObjectCache;

    // Cached scene bounding box:
    AABB mSceneAABB;

    // Submodules for specific tasks (optionals because deffered init):
    std::optional<EnvironmentHandler> mEnvHandler;
    std::optional<ShadowmapHandler>   mShadowmapHandler;
    std::optional<AOHandler>          mAOHandler;
    std::optional<PostProcessor>      mPostProcessor;

    // Additional deletion queues:
    DeletionQueue mSwapchainDeletionQueue;
};
