#pragma once

#include "Terrain.h"

#include <glm/glm.hpp>

#include <optional>

// Block-level physics queries shared by the player and the scripting API.

struct BlockCell {
    int face, i, j, k;
    bool operator==(const BlockCell&) const = default;
};

struct BlockRayHit {
    BlockCell hit;
    std::optional<BlockCell> before;  // the empty cell the ray passed through just before the hit
};

// Marches a planet-local ray through the lattice; returns the first solid cell (or torch) within maxDistance.
std::optional<BlockRayHit> raycastBlocks(const Terrain& terrain, const glm::dvec3& origin, const glm::dvec3& dir,
                                         double maxDistance);
