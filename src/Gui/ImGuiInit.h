#pragma once

#include "Event.h"
#include "VulkanContext.h"

struct GLFWwindow;

struct EventFeedback {
    bool IsBackgroundClicked = false;
};

class ImGuiBackend {
  public:
    ImGuiBackend(GLFWwindow *window, VulkanContext &ctx);
    ~ImGuiBackend();

    ImGuiBackend(const ImGuiBackend &)            = delete;
    ImGuiBackend &operator=(const ImGuiBackend &) = delete;
    ImGuiBackend(ImGuiBackend &&)                 = delete;
    ImGuiBackend &operator=(ImGuiBackend &&)      = delete;

    void BeginFrame();
    void EndFrame();

    EventFeedback OnEvent(Event::EventVariant event);

    void RecordCommands(VkCommandBuffer cmd);

  private:
    void InitVulkanBackend();

  private:
    VulkanContext   &mCtx;
    GLFWwindow      *mWindow;
    VkDescriptorPool mDescriptorPool;
};
