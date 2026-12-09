#pragma once

#include "Common.h"

#include <vma/vk_mem_alloc.h>

struct GLFWwindow;

// Owns the core Vulkan objects: instance, surface, device, queue and memory allocator.
class VulkanContext {
public:
    explicit VulkanContext(GLFWwindow* window);
    ~VulkanContext();
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;  // graphics + present
    uint32_t queueFamily = 0;
    VmaAllocator allocator = VK_NULL_HANDLE;
    bool depthClamp = false;  // optional feature, enabled when the GPU has it (shadow map casters)
    bool samplerAnisotropy = false;  // optional feature, enabled when the GPU has it (block textures)

private:
    void createInstance();
    void pickPhysicalDevice();
    void createDevice();
    void createAllocator();

    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
    bool validation_ = false;
};
