#include "RendererFactory.h"

#include "BindlessPBR.h"
#include "HelloRenderer.h"
#include "Minimal3D.h"
#include "MinimalPBR.h"

#include <utility>

RendererFactory::RendererFactory(VulkanContext &ctx, ShaderManager &manager, FrameInfo &info, Camera &camera)
    : mCtx(ctx)
    , mShaderManager(manager)
    , mInfo(info)
    , mCamera(camera)
{
}

std::unique_ptr<IRenderer> RendererFactory::MakeRenderer(RendererType type)
{
    switch (type)
    {
        case RendererType::Hello:
            return std::make_unique<HelloRenderer>(mCtx, mShaderManager, mInfo, mCamera);
        case RendererType::Minimal3D:
            return std::make_unique<Minimal3DRenderer>(mCtx, mShaderManager, mInfo, mCamera);
        case RendererType::MinimalPBR:
            return std::make_unique<MinimalPbrRenderer>(mCtx, mShaderManager, mInfo, mCamera);
        case RendererType::BindlessPBR:
            return std::make_unique<BindlessPbrRenderer>(mCtx, mShaderManager, mInfo, mCamera);
    }
    std::unreachable();
}