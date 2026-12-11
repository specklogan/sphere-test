#include "Swapchain.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

VkImageView createView(VkDevice device, VkImage image, VkFormat format, VkImageAspectFlags aspect) {
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange = {aspect, 0, 1, 0, 1};
    VkImageView view;
    VK_CHECK(vkCreateImageView(device, &info, nullptr, &view));
    return view;
}

VkSurfaceFormatKHR chooseFormat(VkPhysicalDevice gpu, VkSurfaceKHR surface) {
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data());
    for (const auto& f : formats)
        if ((f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            return f;
    return formats.at(0);
}

// FIFO (vsync) when vsync is on, else mailbox (uncapped, no tearing) or immediate where mailbox is missing.
// WORLDTHING_PRESENT=fifo|mailbox|immediate overrides the setting (profiling: the real frame cost instead of the
// display's refresh rate).
VkPresentModeKHR choosePresentMode(VkPhysicalDevice gpu, VkSurfaceKHR surface, bool vsync) {
    std::vector<VkPresentModeKHR> wanted;
    if (const char* env = std::getenv("WORLDTHING_PRESENT")) {
        if (std::strcmp(env, "mailbox") == 0) wanted = {VK_PRESENT_MODE_MAILBOX_KHR};
        else if (std::strcmp(env, "immediate") == 0) wanted = {VK_PRESENT_MODE_IMMEDIATE_KHR};
    } else if (!vsync) {
        wanted = {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
    }
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, &count, modes.data());
    for (VkPresentModeKHR w : wanted)
        for (VkPresentModeKHR m : modes)
            if (m == w) return m;
    return VK_PRESENT_MODE_FIFO_KHR;  // always supported
}

}  // namespace

Swapchain::Swapchain(VulkanContext& ctx, VkExtent2D desiredExtent) : ctx_(ctx) {
    create(desiredExtent, VK_NULL_HANDLE);
}

Swapchain::~Swapchain() {
    destroyImageResources();
    vkDestroySwapchainKHR(ctx_.device, handle, nullptr);
}

void Swapchain::recreate(VkExtent2D desiredExtent) {
    vkDeviceWaitIdle(ctx_.device);
    destroyImageResources();
    VkSwapchainKHR old = handle;
    create(desiredExtent, old);
    vkDestroySwapchainKHR(ctx_.device, old, nullptr);
}

void Swapchain::create(VkExtent2D desiredExtent, VkSwapchainKHR oldSwapchain) {
    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.physicalDevice, ctx_.surface, &caps));

    if (caps.currentExtent.width != UINT32_MAX) {
        extent = caps.currentExtent;
    } else {
        extent.width = std::clamp(desiredExtent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(desiredExtent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0) imageCount = std::min(imageCount, caps.maxImageCount);

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (auto flag : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
        if (caps.supportedCompositeAlpha & flag) {
            compositeAlpha = flag;
            break;
        }
    }

    const VkSurfaceFormatKHR format = chooseFormat(ctx_.physicalDevice, ctx_.surface);
    colorFormat = format.format;

    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = ctx_.surface;
    info.minImageCount = imageCount;
    info.imageFormat = format.format;
    info.imageColorSpace = format.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = compositeAlpha;
    info.presentMode = choosePresentMode(ctx_.physicalDevice, ctx_.surface, vsync);
    info.clipped = VK_TRUE;
    info.oldSwapchain = oldSwapchain;
    VK_CHECK(vkCreateSwapchainKHR(ctx_.device, &info, nullptr, &handle));

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(ctx_.device, handle, &count, nullptr);
    images.resize(count);
    vkGetSwapchainImagesKHR(ctx_.device, handle, &count, images.data());

    imageViews.resize(count);
    renderFinished.resize(count);
    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (uint32_t i = 0; i < count; ++i) {
        imageViews[i] = createView(ctx_.device, images[i], colorFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        VK_CHECK(vkCreateSemaphore(ctx_.device, &semInfo, nullptr, &renderFinished[i]));
    }

    // Depth buffers
    VkImageCreateInfo depthInfo{};
    depthInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    depthInfo.imageType = VK_IMAGE_TYPE_2D;
    depthInfo.format = depthFormat;
    depthInfo.extent = {extent.width, extent.height, 1};
    depthInfo.mipLevels = 1;
    depthInfo.arrayLayers = 1;
    depthInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    depthInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    // Sampled underwater; copied for the water's reflections and refraction (Renderer, high water quality).
    depthInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    depthInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    for (uint32_t f = 0; f < kFramesInFlight; ++f) {
        VK_CHECK(vmaCreateImage(ctx_.allocator, &depthInfo, &allocInfo, &depthImages[f], &depthAllocations_[f], nullptr));
        depthViews[f] = createView(ctx_.device, depthImages[f], depthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
}

void Swapchain::destroyImageResources() {
    for (uint32_t f = 0; f < kFramesInFlight; ++f) {
        vkDestroyImageView(ctx_.device, depthViews[f], nullptr);
        vmaDestroyImage(ctx_.allocator, depthImages[f], depthAllocations_[f]);
    }
    depthViews = {};
    depthImages = {};
    depthAllocations_ = {};

    for (VkImageView view : imageViews) vkDestroyImageView(ctx_.device, view, nullptr);
    for (VkSemaphore sem : renderFinished) vkDestroySemaphore(ctx_.device, sem, nullptr);
    imageViews.clear();
    renderFinished.clear();
    images.clear();
}
