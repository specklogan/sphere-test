#pragma once

#include "Mesh.h"
#include "Terrain.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>

// A node of a cube-face quadtree. Level L covers (kChunkSize << L) columns per edge as kChunkSize x
// kChunkSize cells, each (1 << L) blocks wide. Level 0 is full-resolution, editable terrain.
struct NodeKey {
    uint8_t face = 0;
    uint8_t level = 0;
    uint16_t x = 0, y = 0;  // node index within the face at this level

    bool operator==(const NodeKey&) const = default;
    NodeKey child(int c) const {
        return {face, static_cast<uint8_t>(level - 1), static_cast<uint16_t>(x * 2 + (c & 1)),
                static_cast<uint16_t>(y * 2 + (c >> 1))};
    }
    int cellSize() const { return 1 << level; }
    int firstColumnI() const { return x * planet::kChunkSize * cellSize(); }
    int firstColumnJ() const { return y * planet::kChunkSize * cellSize(); }
};

struct NodeKeyHash {
    size_t operator()(const NodeKey& k) const {
        return std::hash<uint64_t>{}((uint64_t(k.face) << 40) | (uint64_t(k.level) << 32) |
                                     (uint64_t(k.x) << 16) | k.y);
    }
};

struct NodeMesh {
    NodeKey key;
    uint64_t generation = 0;
    bool skipped = false;  // the build was skipped (node no longer wanted): no meshes
    TerrainMesh terrain;  // opaque terrain, as face records
    MeshData water;       // translucent water faces; colour r = water depth below the corner (blocks * 4)
    glm::dvec3 origin{0.0};      // planet-local; both meshes are relative to it
    glm::vec3 boundsCenter{0.0f};  // origin-relative bounding sphere around both meshes
    float boundsRadius = 0.0f;
};

// Generates and meshes one node. Thread-safe (reads edits under the terrain's shared lock).
NodeMesh buildNodeMesh(const Terrain& terrain, NodeKey key, uint64_t generation);
