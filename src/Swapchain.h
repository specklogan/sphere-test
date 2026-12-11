#pragma once

#include "VulkanContext.h"

#include <array>
#include <vector>

// Swapchain images plus matching depth buffers, one per frame in flight. Recreated on resize.
class Swapchain {
public:
    Swapchain(VulkanContext& ctx, VkExtent2D desiredExtent);
    ~Swapchain();
    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    void recreate(VkExtent2D desiredExtent);

    VkSwapchainKHR handle = VK_NULL_HANDLE;
    VkFormat colorFormat = VK_FORMAT_UNDEFINED;
    static constexpr VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
    VkExtent2D extent{};
    bool vsync = true;  // the present mode on the next create/recreate (see choosePresentMode)

    std::vector<VkImage> images;
    std::vector<VkImageView> imageViews;
    // One per swapchain image: presentation may still hold it after the frame fence signals.
    std::vector<VkSemaphore> renderFinished;

    // Separate depth buffers let a frame start rendering without waiting for the previous one's depth work.
    std::array<VkImage, kFramesInFlight> depthImages{};
    std::array<VkImageView, kFramesInFlight> depthViews{};

private:
    void create(VkExtent2D desiredExtent, VkSwapchainKHR oldSwapchain);
    void destroyImageResources();

    VulkanContext& ctx_;
    std::array<VmaAllocation, kFramesInFlight> depthAllocations_{};
};
