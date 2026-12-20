#include "Application.h"
#include "Pch.h"

#include "Event.h"
#include "ImGuiInit.h"
#include "Keycodes.h"
#include "RenderContext.h"
#include "SceneGui.h"
#include "ShaderManager.h"
#include "SystemWindow.h"
#include "Timer.h"
#include "VulkanContext.h"

#include "imgui.h"
#include <tracy/Tracy.hpp>

#include <optional>
#include <variant>

class Application::Impl {
  public:
    Impl();
    ~Impl() = default;

    void Run();
    void OnEvent(Event::EventVariant event);

  private:
    SystemWindow  mWindow;
    VulkanContext mCtx;
    ImGuiBackend  mImGuiBackend;
    ShaderManager mShaderManager;

    Camera        mCamera;
    RenderContext mRender;

    Scene       mScene;
    SceneEditor mSceneEditor;
    SceneGui    mSceneGui;

    float            mDeltaTimeSeconds = 0.0f;
    Timer::TimePoint mOldTime;

    std::optional<ImVec2> mPickRequested = std::nullopt;

    bool mCursorCaptured  = false;
    bool mStillResizing   = false;
    bool mResizeRequested = false;
};

// NOTE: Renderer must be initialized after imgui backend, since it may need
// imgui descriptor pool to allocate descriptors
// for debug images:

Application::Impl::Impl()
    : mWindow(800, 600, "Vulkanik", static_cast<void *>(this))
    , mCtx(mWindow)
    , mImGuiBackend(mWindow.Get(), mCtx)
    , mShaderManager(mCtx, "assets/shaders", "assets/spirv")
    , mRender(mCtx, mImGuiBackend, mShaderManager, mCamera)
    , mSceneEditor(mScene)
    , mSceneGui(mSceneEditor, mCamera)
{
    mWindow.SetEventCallback([](void *usrPtr, Event::EventVariant event) {
        auto app = static_cast<Impl *>(usrPtr);
        app->OnEvent(event);
    });

    // First-time scene loading
    mRender.LoadScene(mScene);
    mScene.ClearUpdateFlags();
}

void Application::Impl::Run()
{
    while (!mWindow.ShouldClose())
    {
        // Update delta time:
        auto currentTime  = Timer::Now();
        mDeltaTimeSeconds = Timer::GetDiffSeconds(currentTime, mOldTime);
        mOldTime          = currentTime;

        // Poll system events:
        mWindow.PollEvents();

        // Recreate swapchain and related resources if necessary:
        {
            bool handleResize = !mStillResizing && (mResizeRequested || !mCtx.ActiveSwapchain->Ok);

            // Bailing from doing the rendering while resizing as with current
            // setup it would be invalid anyway, and recreating all resources
            // each frame to make it valid makes the resize less responsive.
            if (mStillResizing)
            {
                // Setting this to false each frame to catch first non-resizing frame:
                mStillResizing = false;
                continue;
            }

            if (handleResize)
            {
                mRender.ResizeSwapchain();
                mResizeRequested = false;
            }
        }

        // Reload shaders if necessary:
        if (mShaderManager.CompilationScheduled())
        {
            mShaderManager.CompileBytecode();
            mRender.RebuildPipelines();
        }

        // Reload the scene if necessary:
        if (mScene.UpdateRequested())
        {
            mRender.LoadScene(mScene);
        }

        // Handle object picking if requested:
        if (mPickRequested.has_value())
        {
            auto pos       = *mPickRequested;
            mPickRequested = std::nullopt;

            auto pickedId = mRender.PickObjectId(pos.x, pos.y);
            mSceneGui.SetSelection(pickedId);
        }

        // Run update functions:
        {
            const auto extent = mCtx.ActiveSwapchain->Extent;

            mCamera.OnUpdate(mDeltaTimeSeconds, extent.width, extent.height);
            mRender.OnUpdate(mDeltaTimeSeconds);
            mSceneEditor.OnUpdate();
        }

        // Collect imgui calls:
        {
            mImGuiBackend.BeginFrame();
            mCamera.OnImGui();
            mRender.OnImGui();
            mSceneGui.OnImGui();
            mImGuiBackend.EndFrame();
        }

        // Render things:
        mRender.OnRender(mSceneGui.GetSelection());

        // Tracy profiler hook:
        FrameMark;
    }

    // Make sure GPU is idle before member destructors run:
    vkDeviceWaitIdle(mCtx.Device);
}

void Application::Impl::OnEvent(Event::EventVariant event)
{
    // Handle framebuffer resize (Vulkan logic should catch that by itself, but just to be
    // sure...):
    if (std::holds_alternative<Event::FramebufferResize>(event))
    {
        auto resize = std::get<Event::FramebufferResize>(event);

        auto &swapchain = *mCtx.ActiveSwapchain;

        swapchain.Cfg.RequestedWidth  = resize.Width;
        swapchain.Cfg.RequestedHeight = resize.Height;

        mStillResizing   = true;
        mResizeRequested = true;

        return;
    }

    // Use escape to capture/release the cursor:
    if (std::holds_alternative<Event::Key>(event))
    {
        auto keyEvent = std::get<Event::Key>(event);

        // Toggle cursor capture state on escape being pressed:
        if (keyEvent.Keycode == VKTB_KEY_ESCAPE && keyEvent.Action == VKTB_PRESS)
        {
            mCursorCaptured = !mCursorCaptured;

            if (mCursorCaptured)
                mWindow.CaptureCursor();
            else
                mWindow.FreeCursor();
        }
    }

    // If cursor caputured - propagate to camera/renderer event handling:
    if (mCursorCaptured)
    {
        mCamera.OnEvent(event);
        mRender.OnEvent(event);
    }

    // If cursor not captured - use imgui event handling:
    else
    {
        mSceneGui.OnEvent(event);

        auto feedback = mImGuiBackend.OnEvent(event);

        if (feedback.IsBackgroundClicked)
        {
            // TODO: when input buffers are implemented maybe fetch
            // mouse pos from there, instead of calling to imgui
            mPickRequested = ImGui::GetMousePos();
        }
    }
}

Application::Application()
    : mPImpl(std::make_unique<Impl>())
{
}

Application::~Application()
{
}

void Application::Run()
{
    mPImpl->Run();
}