#pragma once

#include "Buffer.h"
#include "Camera.h"
#include "DeletionQueue.h"
#include "Event.h"
#include "Frame.h"
#include "ImGuiInit.h"
#include "RendererFactory.h"
#include "Scene.h"
#include "VulkanContext.h"
#include "VulkanStatistics.h"

#include <memory>

class RenderContext {
  public:
    RenderContext(VulkanContext &ctx, ImGuiBackend &backend, ShaderManager &manager, Camera &camera);

    RenderContext(const RenderContext &)            = delete;
    RenderContext &operator=(const RenderContext &) = delete;
    RenderContext(RenderContext &&)                 = delete;
    RenderContext &operator=(RenderContext &&)      = delete;

    void OnUpdate(float deltaTime);
    void OnImGui();
    void OnRender(std::optional<SceneKey> highlightedObj);
    void OnEvent(Event::EventVariant event);

    void     ResizeSwapchain();
    void     LoadScene(Scene &scene);
    void     RebuildPipelines();
    SceneKey PickObjectId(float x, float y);

  private:
    void GuiSwapchain();
    void GuiSwapchainNative();

    void DrawFrame(std::optional<SceneKey> highlightedObj);
    void DrawUI(VkCommandBuffer cmd, VkImageView swapchainView);

  private:
    VulkanContext &mCtx;
    ImGuiBackend  &mImGuiBackend;
    ShaderManager &mShaderManager;
    Camera        &mCamera;

    FrameInfo mFrameInfo;

    RendererFactory            mFactory;
    std::unique_ptr<IRenderer> mRenderer;

    // Object picking related data:
    struct {
        std::optional<Texture> Target;
        std::optional<Texture> Depth;
        std::optional<Buffer>  ReadbackBuffer;
    } mPicking;

    bool                      mShowStats = false;
    VulkanStatisticsCollector mStatsCollector;

    DeletionQueue mMainDeletionQueue;
};