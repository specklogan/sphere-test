#pragma once

#include "Planet.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <vector>

class Terrain;
class WorldMap;

// Rivers and lakes from a drainage network on the world map's coarse grid (6 faces x kGrid x kGrid cells of
// kCell columns), worked out once at startup:
//
// - the macro elevation is depression-filled from the sea (priority flood), so every land cell drains to the sea;
// - each cell flows to its lowest neighbour on the filled surface, and collects the runoff (precipitation) of
//   every cell upstream; cells that collect enough carry a river, filled depressions deep enough hold a lake;
// - a river is a chain of segments between jittered points of the cells it flows through, its width growing
//   with the runoff it carries and its water level taken from the actual ground at each point, made to fall
//   monotonically downstream (lakes are flat: one level per lake).
//
// Terrain::shape carves the channels and grades the valleys around them (see query).
class Rivers {
public:
    Rivers(const Terrain& terrain, const WorldMap& map, uint32_t seed, bool enabled);
    ~Rivers();

    struct Hit {
        bool lake;
        double mask;   // lakes: 0..1, > 0.5 is water (the lake's outline is where it crosses 0.5)
        double dist;   // rivers: blocks from the channel's centre line
        double width;  // rivers: channel half-width in blocks
        double depth;  // rivers: channel depth at the centre line
        double level;  // water surface, layers (fractional; the water fills up to floor(level))
    };
    // The river or lake whose valley or shore reaches a direction, if any (a lake wins over a river).
    std::optional<Hit> query(const glm::dvec3& dir) const;
    // Blocks a valley reaches past the channel edge: kValleyBase plus kValleyScale per block of half-width.
    static constexpr double kValleyScale = 4.0;
    static constexpr double kValleyBase = 20.0;

    bool enabled() const { return enabled_; }
    size_t riverCells() const { return riverCells_; }
    size_t lakeCells() const { return lakeCells_; }

private:
    void build();
    int cellIndex(int face, int x, int y) const;
    // The cell holding a face lattice point, wrapped onto the face that owns it.
    int cellAt(int face, double u, double v) const;
    // Cell (face, x, y) where x, y may lie one past the face edge: wrapped.
    int wrapCell(int face, int x, int y) const;
    glm::dvec3 jitteredPoint(int cell) const;  // unit direction of the point the river passes through

    const Terrain& terrain_;
    const WorldMap& map_;
    uint32_t seed_;
    bool enabled_;

    // Per cell.
    std::vector<int32_t> down_;    // cell it drains into, or -1 (the sea, or not wet)
    std::vector<uint8_t> kind_;    // 0 dry, 1 river, 2 lake, 3 sea
    std::vector<float> level_;     // water level (wet cells; 0 for sea)
    std::vector<float> halfWidth_, depth_;  // river cells
    std::vector<glm::dvec3> point_;          // wet and sea cells: the river's point
    std::vector<int32_t> mainUp_;            // wet cells: the wet cell upstream carrying the most water, or -1
    // For each cell, the wet cells whose segments can reach it: near_[nearStart_[c] .. nearStart_[c + 1]).
    std::vector<uint32_t> nearStart_;
    std::vector<int32_t> near_;
    size_t riverCells_ = 0, lakeCells_ = 0;
};
