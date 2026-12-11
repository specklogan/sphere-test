#include "Shadows.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float kSplitLambda = 0.85f;  // 0 = linear splits, 1 = logarithmic
constexpr float kSplitNear = 1.0f;     // near distance used for the split scheme
constexpr double kPullback = 1500.0;   // extra depth towards the sun without depth clamp

}  // namespace

bool CascadeSet::mayCast(int i, const glm::vec3& sphereCenter, float sphereRadius) const {
    // Its shadow runs away from the sun: it reaches the slice if it overlaps the slice's light-space x/y
    // bounds and is not entirely further from the sun than every receiver.
    const float x = glm::dot(sphereCenter, lightX), y = glm::dot(sphereCenter, lightY);
    const float z = glm::dot(sphereCenter, lightZ);
    const float r = sphereRadius;
    return x + r >= receiverMin[i].x && x - r <= receiverMax[i].x && y + r >= receiverMin[i].y &&
           y - r <= receiverMax[i].y && z + r >= receiverMinZ[i];
}

CascadeSet computeCascades(const glm::dvec3& cam, const glm::mat4& view, float fovY, float aspect,
                           const glm::dvec3& sunDir, bool depthClamp, uint32_t mapSize, float distance) {
    CascadeSet set;

    // Light basis. The reference axis only has to be stable from frame to frame.
    const glm::dvec3 lz = glm::normalize(sunDir);
    const glm::dvec3 ref = std::abs(lz.y) < 0.95 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const glm::dvec3 lx = glm::normalize(glm::cross(ref, lz));
    const glm::dvec3 ly = glm::cross(lz, lx);
    set.lightX = glm::vec3(lx);
    set.lightY = glm::vec3(ly);
    set.lightZ = glm::vec3(lz);

    // Camera axes in world space (the view matrix is rotation only).
    const glm::vec3 right(view[0][0], view[1][0], view[2][0]);
    const glm::vec3 upAxis(view[0][1], view[1][1], view[2][1]);
    const glm::vec3 forward = -glm::vec3(view[0][2], view[1][2], view[2][2]);

    const float ty = std::tan(fovY * 0.5f), tx = ty * aspect;
    const float k2 = 1.0f + tx * tx + ty * ty;  // squared length of a frustum corner ray per unit depth

    float prev = 0.0f;
    for (int i = 0; i < kShadowCascades; ++i) {
        const float f = static_cast<float>(i + 1) / kShadowCascades;
        const float logSplit = kSplitNear * std::pow(distance / kSplitNear, f);
        const float linSplit = kSplitNear + (distance - kSplitNear) * f;
        const float far = kSplitLambda * logSplit + (1.0f - kSplitLambda) * linSplit;
        const float near = prev;
        prev = far;

        // Bounding sphere of the frustum slice [near, far]: centred on the view axis, rotation-invariant,
        // so the cascade's size never changes as the camera turns.
        float z = k2 * (near + far) * 0.5f;
        float radius;
        if (z >= far) {
            z = far;
            radius = std::sqrt(k2 - 1.0f) * far;
        } else {
            radius = std::sqrt((k2 - 1.0f) * near * near + (near - z) * (near - z));
        }
        radius = std::ceil(radius);  // a fixed texel size between frames

        // Snap the centre to whole texels along the light's x and y, in planet-local coordinates.
        const double texel = 2.0 * radius / mapSize;
        const glm::dvec3 worldCenter = cam + glm::dvec3(forward) * static_cast<double>(z);
        const double u = std::floor(glm::dot(worldCenter, lx) / texel) * texel;
        const double v = std::floor(glm::dot(worldCenter, ly) / texel) * texel;
        const double w = glm::dot(worldCenter, lz);
        const glm::dvec3 snapped = lx * u + ly * v + lz * w;
        const glm::vec3 c(snapped - cam);

        // Orthographic projection: x, y in [-1, 1] across the sphere; depth 0 at the sun side, 1 behind it.
        const float pull = depthClamp ? 0.0f : static_cast<float>(kPullback);
        const float depthRange = 2.0f * radius + pull;
        glm::mat4 m(0.0f);
        const glm::vec3 X = set.lightX / radius, Y = set.lightY / radius, Z = -set.lightZ / depthRange;
        for (int col = 0; col < 3; ++col) {
            m[col][0] = X[col];
            m[col][1] = Y[col];
            m[col][2] = Z[col];
        }
        m[3][0] = -glm::dot(X, c);
        m[3][1] = -glm::dot(Y, c);
        m[3][2] = -glm::dot(Z, c) + (radius + pull) / depthRange;
        m[3][3] = 1.0f;

        set.viewProj[i] = m;
        set.splits[i] = far;
        set.texel[i] = static_cast<float>(texel);
        // Receiver bounds: the slice's eight corners in light space, clipped to the map's own square.
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (int k = 0; k < 8; ++k) {
            const float d = (k & 4) ? far : near;
            const glm::vec3 p = forward * d + right * (((k & 1) ? tx : -tx) * d) + upAxis * (((k & 2) ? ty : -ty) * d);
            const glm::vec3 l(glm::dot(p, set.lightX), glm::dot(p, set.lightY), glm::dot(p, set.lightZ));
            lo = glm::min(lo, l);
            hi = glm::max(hi, l);
        }
        const glm::vec2 cl(glm::dot(c, set.lightX), glm::dot(c, set.lightY));
        set.receiverMin[i] = glm::max(glm::vec2(lo), cl - radius);
        set.receiverMax[i] = glm::min(glm::vec2(hi), cl + radius);
        set.receiverMinZ[i] = lo.z;
    }
    return set;
}
