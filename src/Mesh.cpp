#include "Mesh.h"

#include <glm/gtc/constants.hpp>

#include <cmath>

namespace {
constexpr glm::u8vec4 kWhite{255, 255, 255, 255};
}

MeshData generateUVSphere(uint32_t stacks, uint32_t slices) {
    const uint32_t ringSize = slices + 1;
    MeshData mesh;
    mesh.vertices.reserve((stacks + 1) * ringSize);
    mesh.indices.reserve(stacks * slices * 6);

    for (uint32_t i = 0; i <= stacks; ++i) {
        const float phi = glm::pi<float>() * static_cast<float>(i) / static_cast<float>(stacks);
        for (uint32_t j = 0; j <= slices; ++j) {
            const float theta = glm::two_pi<float>() * static_cast<float>(j) / static_cast<float>(slices);
            const glm::vec3 p{std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta)};
            mesh.vertices.push_back({p, packNormal(p), kWhite});
        }
    }

    for (uint32_t i = 0; i < stacks; ++i) {
        for (uint32_t j = 0; j < slices; ++j) {
            const uint32_t a = i * ringSize + j;  // current ring
            const uint32_t b = a + ringSize;      // ring below
            if (i != 0) mesh.indices.insert(mesh.indices.end(), {a, a + 1, b});
            if (i != stacks - 1) mesh.indices.insert(mesh.indices.end(), {a + 1, b + 1, b});
        }
    }
    return mesh;
}

MeshData generateCylinder(float radius, float height, uint32_t slices) {
    MeshData mesh;
    auto addVertex = [&](glm::vec3 p, glm::vec3 n) {
        mesh.vertices.push_back({p, packNormal(n), kWhite});
        return static_cast<uint32_t>(mesh.vertices.size() - 1);
    };

    // Side wall: two vertices per slice edge with outward normals.
    for (uint32_t j = 0; j <= slices; ++j) {
        const float t = glm::two_pi<float>() * static_cast<float>(j) / static_cast<float>(slices);
        const glm::vec3 n{std::cos(t), 0.0f, std::sin(t)};
        addVertex(n * radius, n);
        addVertex(n * radius + glm::vec3(0, height, 0), n);
    }
    for (uint32_t j = 0; j < slices; ++j) {
        const uint32_t b0 = j * 2, t0 = b0 + 1, b1 = b0 + 2, t1 = b0 + 3;
        // Outward CCW: going around +theta (x -> z) is clockwise seen from outside, so wind b0, t0, b1.
        mesh.indices.insert(mesh.indices.end(), {b0, t0, b1, b1, t0, t1});
    }

    // Caps.
    for (int cap = 0; cap < 2; ++cap) {
        const float y = cap ? height : 0.0f;
        const glm::vec3 n{0.0f, cap ? 1.0f : -1.0f, 0.0f};
        const uint32_t center = addVertex({0, y, 0}, n);
        const uint32_t first = static_cast<uint32_t>(mesh.vertices.size());
        for (uint32_t j = 0; j <= slices; ++j) {
            const float t = glm::two_pi<float>() * static_cast<float>(j) / static_cast<float>(slices);
            addVertex({std::cos(t) * radius, y, std::sin(t) * radius}, n);
        }
        for (uint32_t j = 0; j < slices; ++j) {
            if (cap) mesh.indices.insert(mesh.indices.end(), {center, first + j + 1, first + j});
            else mesh.indices.insert(mesh.indices.end(), {center, first + j, first + j + 1});
        }
    }
    return mesh;
}
