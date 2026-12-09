#include "Physics.h"

#include <cmath>

std::optional<BlockRayHit> raycastBlocks(const Terrain& terrain, const glm::dvec3& origin, const glm::dvec3& dir,
                                         double maxDistance) {
    std::optional<BlockCell> previous;
    planet::Column heightCol{-1, 0, 0};  // the column whose height is cached: the ray stays in one for many steps
    int height = 0;
    for (double t = 0.0; t <= maxDistance; t += 0.02) {
        const planet::LatticePos lp = planet::worldToLattice(origin + dir * t);
        const planet::Column c = planet::wrapColumn(lp.face, static_cast<int>(std::floor(lp.u)),
                                                    static_cast<int>(std::floor(lp.v)));
        const BlockCell cell{c.face, c.i, c.j, static_cast<int>(std::floor(lp.k))};
        if (previous && *previous == cell) continue;
        if (c.face != heightCol.face || c.i != heightCol.i || c.j != heightCol.j) {
            heightCol = c;
            height = terrain.columnHeight(c);
        }
        if (isTargetable(terrain.blockAt(c, height, cell.k))) return BlockRayHit{cell, previous};
        previous = cell;
    }
    return std::nullopt;
}
