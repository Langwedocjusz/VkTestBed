#pragma once

#include "Renderer.h"

#include <memory>

enum class RendererType
{
    Hello,
    Minimal3D,
    MinimalPBR,
    // TODO: BindlessPBR,
};

class RendererFactory {
  public:
    RendererFactory(VulkanContext &ctx, ShaderManager &manager, FrameInfo &info, Camera &camera);
    
    std::unique_ptr<IRenderer> MakeRenderer(RendererType type);

  private:
    VulkanContext &mCtx;
    ShaderManager &mShaderManager;
    FrameInfo     &mInfo;
    Camera        &mCamera;
};
