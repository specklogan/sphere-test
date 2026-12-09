#pragma once

#include <vulkan/vulkan.h>

#include <stdexcept>
#include <string>

#define VK_CHECK(expr)                                                                        \
    do {                                                                                      \
        VkResult vkCheckResult_ = (expr);                                                     \
        if (vkCheckResult_ != VK_SUCCESS)                                                     \
            throw std::runtime_error("Vulkan error " + std::to_string(vkCheckResult_) +       \
                                     " at " #expr " (" __FILE__ ":" +                         \
                                     std::to_string(__LINE__) + ")");                         \
    } while (0)

inline constexpr uint32_t kFramesInFlight = 2;
