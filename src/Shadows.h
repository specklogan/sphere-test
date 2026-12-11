#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstdint>

// Cascaded sun shadow maps. Everything here is camera-relative, like the rest of the renderer, but the
// cascade centres are snapped to whole shadow texels in planet-local double precision, so shadow edges do not
// shimmer as the camera moves.
inline constexpr int kShadowCascades = 4;
inline constexpr uint32_t kShadowMapSize = 2048;    // default map size per cascade (the Shadows setting)
inline constexpr float kShadowDistance = 1500.0f;  // default reach of the last cascade (the Shadow Distance setting)

struct CascadeSet {
    std::array<glm::mat4, kShadowCascades> viewProj{};  // camera-relative position -> shadow clip space
    glm::vec4 splits{0.0f};  // far view depth of each cascade
    glm::vec4 texel{0.0f};   // world size of one shadow texel, per cascade

    // For caster culling, in light space (camera-relative dot products with the light axes): the bounds of the
    // receivers each cascade serves (its frustum slice), open towards the sun. Casters there are clamped onto
    // the near plane.
    std::array<glm::vec2, kShadowCascades> receiverMin{}, receiverMax{};
    std::array<float, kShadowCascades> receiverMinZ{};
    glm::vec3 lightX{0.0f}, lightY{0.0f}, lightZ{0.0f};  // lightZ points towards the sun

    // Could a sphere (camera-relative centre) cast a shadow onto anything cascade i shades?
    bool mayCast(int i, const glm::vec3& sphereCenter, float sphereRadius) const;
};

// cam is planet-local; view is the camera's rotation-only view matrix; sunDir points towards the sun.
// depthClamp: casters beyond the near plane are clamped (VkPipelineRasterizationStateCreateInfo::depthClampEnable),
// otherwise the light frustum is pulled back to include them.
// mapSize: texels per cascade edge (for texel snapping); distance: the view depth the last cascade reaches.
CascadeSet computeCascades(const glm::dvec3& cam, const glm::mat4& view, float fovY, float aspect,
                           const glm::dvec3& sunDir, bool depthClamp, uint32_t mapSize = kShadowMapSize,
                           float distance = kShadowDistance);
