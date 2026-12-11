#include "ChunkMesher.h"

#include "BlockTextures.h"
#include "Caves.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <optional>
#include <vector>

namespace {

constexpr int C = planet::kChunkSize;
constexpr int kMaxTreeLevel = 2;  // coarsest LOD level that draws trees (cells 4 blocks wide)
constexpr int kMaxCaveLevel = 1;  // coarsest level that shows caves (only their openings to the sky)
// Cells of generated rock in the volume: the actual rock type (Terrain::stoneAt) is only worked out for the few
// cells that show a face.
constexpr Block kRock = Block::Count;
constexpr int P = C + 2;  // padded edge: one neighbour cell on each side

// Sky light, as in Minecraft: 15 in every cell open straight up to the sky, then one less per step through
// non-solid cells. It decides how much of the sky and ground bounce reaches a face (see mesh.frag).
constexpr int kMaxSky = 15;
// Columns beyond the node edge the flood fill covers: light from further out has died out before the padding.
constexpr int kSkyMargin = kMaxSky;
constexpr int kSkyEdge = C + 2 * kSkyMargin;
constexpr uint8_t kSkyOpaque = 255;
// Per-corner sky light in eighths of a level (see cornerSky): full light at every corner.
constexpr std::array<uint8_t, 4> kFullSky = {kMaxSky * 8, kMaxSky * 8, kMaxSky * 8, kMaxSky * 8};

// Corner offsets (x = u, y = v, z = layer) of each face, counter-clockwise seen from outside.
// Directions: +x, -x, +y, -y, +z (up), -z (down).
constexpr int kFaceCorners[6][4][3] = {
    {{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}},
    {{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}},
    {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}},
    {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}},
    {{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}},
    {{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}},
};
constexpr int kDirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

// Index of the first cell above the solid part of a column with surface height h (cells of sv layers).
// A cell is solid when its centre layer is below h.
int topCell(int h, int sv) { return static_cast<int>(std::ceil(static_cast<double>(h) / sv - 0.5)); }

// The tree candidate of one tree grid cell (see Terrain::treeInCell), keyed by face and cell.
struct CellTree {
    uint64_t key;
    std::optional<std::pair<planet::Column, Tree>> tree;
};

class Builder {
public:
    Builder(const Terrain& terrain, NodeKey key) : terrain_(terrain), key_(key) {
        s_ = key.cellSize();
        sv_ = std::max(1, s_ >> 2);  // coarse levels keep finer vertical steps than horizontal ones
        i0_ = key.firstColumnI();
        j0_ = key.firstColumnJ();
        // Reuse this thread's buffers from its previous build (their capacity: no reallocation per build).
        Scratch& s = scratch();
        volume_.swap(s.volume);
        treeCells_.swap(s.treeCells);
        trees_.swap(s.trees);
        coarseCarves_.swap(s.coarseCarves);
        sky_.v.swap(s.sky);
        blk_.v.swap(s.blk);
        lightCols_.swap(s.lightCols);
        pending_.swap(s.pending);
        trees_.clear();
        pending_.clear();
        sky_.v.clear();
        blk_.v.clear();
        pending_.reserve(s.faces);
    }
    ~Builder() {
        Scratch& s = scratch();
        volume_.swap(s.volume);
        treeCells_.swap(s.treeCells);
        trees_.swap(s.trees);
        coarseCarves_.swap(s.coarseCarves);
        sky_.v.swap(s.sky);
        blk_.v.swap(s.blk);
        lightCols_.swap(s.lightCols);
        pending_.swap(s.pending);
    }
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    NodeMesh build(uint64_t generation) {
        sampleColumns();
        collectTrees();
        fillVolume();
        computeLight();

        for (int cy = 0; cy <= C; ++cy)
            for (int cx = 0; cx <= C; ++cx)
                cornerDirs_[cy * (C + 1) + cx] =
                    planet::latticeDir(key_.face, i0_ + static_cast<double>(cx) * s_, j0_ + static_cast<double>(cy) * s_);
        origin_ = planet::latticeDir(key_.face, i0_ + C * s_ * 0.5, j0_ + C * s_ * 0.5) * planet::kRadius;
        smoothNormals();

        meshCells();
        meshSkirts();
        mergeTopFaces();
        finishTerrain();

        NodeMesh out;
        out.key = key_;
        out.generation = generation;
        out.origin = origin_;
        if (!out_.faces.empty() || !water_.vertices.empty()) {
            out.boundsCenter = (boundsMin_ + boundsMax_) * 0.5f;
            out.boundsRadius = glm::length(boundsMax_ - boundsMin_) * 0.5f;
        }
        scratch().faces = std::max(scratch().faces / 2, out_.faces.size());
        out.terrain = std::move(out_);
        out.water = std::move(water_);
        return out;
    }

private:
    int col(int cx, int cy) const { return (cy + 1) * P + (cx + 1); }  // cx, cy in [-1, C]
    Block& cell(int cx, int cy, int cz) { return volume_[(cz - zLo_) * P * P + col(cx, cy)]; }

    // Planet direction through the centre of cell (cx, cy), cx and cy in [-1, C].
    const glm::dvec3& cellDir(int cx, int cy) const { return cellDirs_[col(cx, cy)]; }

    void sampleColumns() {
        for (int cy = -1; cy <= C; ++cy)
            for (int cx = -1; cx <= C; ++cx)
                cellDirs_[col(cx, cy)] = planet::latticeDir(key_.face, i0_ + (cx + 0.5) * s_, j0_ + (cy + 0.5) * s_);
        for (int cy = -1; cy <= C; ++cy) {
            for (int cx = -1; cx <= C; ++cx) {
                int h;
                if (key_.level == 0) {
                    // Exactly the lookup collision uses, including past face edges. The cave tile caches the
                    // column heights too.
                    columns_[col(cx, cy)] = planet::wrapColumn(key_.face, i0_ + cx, j0_ + cy);
                    caveCols_[col(cx, cy)] = caveColumn(columns_[col(cx, cy)]);
                    infos_[col(cx, cy)] = caveCols_[col(cx, cy)].info;
                    h = caveCols_[col(cx, cy)].h;
                } else {
                    // The column at the cell's centre stands for the cell (rock strata, cave openings).
                    columns_[col(cx, cy)] = planet::wrapColumn(key_.face, i0_ + cx * s_ + s_ / 2, j0_ + cy * s_ + s_ / 2);
                    infos_[col(cx, cy)] = terrain_.column(cellDir(cx, cy));
                    h = infos_[col(cx, cy)].h;
                }
                heights_[col(cx, cy)] = h;
            }
        }
    }

    // Generated trees whose blocks can reach this node's padded volume. Level 0 visits every column within
    // reach (wrapped past face edges, like the collision lookup); coarse levels visit the tree grid cells on
    // this face only and set each tree on the coarse ground of the cell holding its trunk. Coarser levels
    // draw no trees: they would be smaller than a cell (farColors darkens forests instead).
    void collectTrees() {
        if (key_.level > kMaxTreeLevel) return;
        constexpr int R = kTreeRadius;
        if (key_.level == 0) {
            // Each tree grid cell holds at most one candidate, shared by its 25 columns: evaluate every cell
            // once (columns wrap past face edges, so cells are keyed by the face that owns them).
            constexpr int G = Terrain::kTreeGrid;
            std::vector<CellTree>& cells = treeCells_;
            cells.clear();
            for (int ly = -1 - R; ly <= C + R; ++ly)
                for (int lx = -1 - R; lx <= C + R; ++lx) {
                    const planet::Column c = planet::wrapColumn(key_.face, i0_ + lx, j0_ + ly);
                    const uint64_t cellKey =
                        (uint64_t(c.face) << 48) | (uint64_t(uint32_t(c.i / G)) << 24) | uint64_t(uint32_t(c.j / G));
                    const CellTree* found = nullptr;
                    for (auto it = cells.rbegin(); it != cells.rend(); ++it)  // recent cells first
                        if (it->key == cellKey) {
                            found = &*it;
                            break;
                        }
                    if (!found) {
                        cells.push_back({cellKey, terrain_.treeInCell(c.face, c.i / G, c.j / G)});
                        found = &cells.back();
                    }
                    if (found->tree && found->tree->first.i == c.i && found->tree->first.j == c.j)
                        trees_.push_back({lx, ly, found->tree->second.baseK, found->tree->second});
                }
            return;
        }
        const int iLo = i0_ - s_ - R, iHi = i0_ + (C + 1) * s_ + R;
        const int jLo = j0_ - s_ - R, jHi = j0_ + (C + 1) * s_ + R;
        constexpr int G = Terrain::kTreeGrid;
        for (int gy = planet::floorDiv(jLo, G); gy <= planet::floorDiv(jHi, G); ++gy)
            for (int gx = planet::floorDiv(iLo, G); gx <= planet::floorDiv(iHi, G); ++gx) {
                const auto found = terrain_.treeInCell(key_.face, gx, gy, key_.level <= kMaxCaveLevel);
                if (!found) continue;
                const auto& [c, t] = *found;
                if (c.i < iLo || c.i >= iHi || c.j < jLo || c.j >= jHi) continue;
                const int lx = c.i - i0_, ly = c.j - j0_;
                const int cx = planet::floorDiv(lx, s_), cy = planet::floorDiv(ly, s_);
                int ground;
                if (cx >= -1 && cx <= C && cy >= -1 && cy <= C) {
                    ground = heights_[col(cx, cy)];
                } else {
                    const double u = i0_ + (cx + 0.5) * s_, v = j0_ + (cy + 0.5) * s_;
                    ground = static_cast<int>(std::floor(terrain_.height(planet::latticeDir(key_.face, u, v))));
                }
                if (ground <= planet::kSeaLevel) continue;  // the coarse cell rounds it into the sea
                if (cx >= -1 && cx <= C && cy >= -1 && cy <= C && ground < infos_[col(cx, cy)].water) continue;
                trees_.push_back({lx, ly, ground, t});
            }
    }

    // Writes the trees into open cells of the volume. Leaves are point-sampled at each cell's centre column (the
    // trunk column in the trunk's cell), so coarse canopies keep about their true width (marking every cell a canopy touches would double it). Trunks
    // go in afterwards, into the cell holding the trunk column, only where no leaves landed: a coarse cell that
    // holds both shows the canopy. At level 0 this is an exact copy.
    void stampTrees() {
        constexpr int R = kTreeRadius;
        for (const PlacedTree& pt : trees_)
            for (int dk = 0; dk < kTreeMaxHeight; ++dk) {
                const int cz = planet::floorDiv(pt.base + dk, sv_);
                if (cz <= zLo_ || cz >= zHi_) continue;
                for (int cy = std::max(-1, planet::floorDiv(pt.ly - R, s_)); cy <= std::min(C, planet::floorDiv(pt.ly + R, s_)); ++cy)
                    for (int cx = std::max(-1, planet::floorDiv(pt.lx - R, s_)); cx <= std::min(C, planet::floorDiv(pt.lx + R, s_)); ++cx) {
                        // The trunk's own cell samples the trunk column, so the canopy always caps the trunk.
                        const int dx = cx == planet::floorDiv(pt.lx, s_) ? 0 : cx * s_ + s_ / 2 - pt.lx;
                        const int dy = cy == planet::floorDiv(pt.ly, s_) ? 0 : cy * s_ + s_ / 2 - pt.ly;
                        const Block b = Terrain::treeBlock(pt.tree, dx, dy, dk);
                        if (!isTreeLeaves(b)) continue;
                        Block& cellBlock = cell(cx, cy, cz);
                        if (cellBlock == Block::Air) cellBlock = b;
                    }
            }
        for (const PlacedTree& pt : trees_) {
            const int cx = planet::floorDiv(pt.lx, s_), cy = planet::floorDiv(pt.ly, s_);
            if (cx < -1 || cx > C || cy < -1 || cy > C) continue;
            for (int dk = 0; dk < kTreeMaxHeight; ++dk) {
                Block b = Terrain::treeBlock(pt.tree, 0, 0, dk);
                const int cz = planet::floorDiv(pt.base + dk, sv_);
                if (!isTreeLog(b) || cz <= zLo_ || cz >= zHi_) continue;
                // A trunk as wide as a 4-block cell reads as a pillar (and birch bark as a white one): from
                // that far it is drawn as part of one green clump.
                if (s_ >= 4) b = Terrain::treeBlock(pt.tree, 0, 0, pt.tree.trunk);
                Block& cellBlock = cell(cx, cy, cz);
                if (cellBlock == Block::Air) cellBlock = b;
            }
        }
    }

    // Generated plants (level 0 only), after the trees: land plants only into air, sea plants only into water.
    // A stack is placed whole or not at all, as Terrain::blockAt does for two-block plants.
    void stampPlants() {
        for (int cy = -1; cy <= C; ++cy)
            for (int cx = -1; cx <= C; ++cx) {
                const PlantStack p = terrain_.plants(columns_[col(cx, cy)], infos_[col(cx, cy)]);
                if (p.count == 0 || p.k0 <= zLo_ || p.k0 + p.count > zHi_) continue;
                const Block want = isWaterlogged(p.blocks[0]) ? Block::Water : Block::Air;
                bool clear = true;
                for (int n = 0; n < p.count && clear; ++n) clear = cell(cx, cy, p.k0 + n) == want;
                if (!clear) continue;
                for (int n = 0; n < p.count; ++n) cell(cx, cy, p.k0 + n) = p.blocks[n];
            }
    }

    // The smoothed terrain normal at each cell corner (corner indices 0..C), from the surface points of the four
    // columns that share it: the normal of the slope the steps approximate. Distant faces are shaded with it so
    // a staircase too small on screen to resolve reads as the slope instead of aliasing into stripes. Uses only
    // the padded columns, so neighbouring nodes of one level agree along their shared edge. Edits are ignored:
    // the fade only applies far away.
    void smoothNormals() {
        std::array<glm::dvec3, P * P> surface;
        for (int cy = -1; cy <= C; ++cy)
            for (int cx = -1; cx <= C; ++cx)
                surface[col(cx, cy)] = cellDir(cx, cy) * (planet::kRadius + heights_[col(cx, cy)]);
        for (int y = 0; y <= C; ++y)
            for (int x = 0; x <= C; ++x) {
                const glm::dvec3 diagA = surface[col(x, y)] - surface[col(x - 1, y - 1)];
                const glm::dvec3 diagB = surface[col(x - 1, y)] - surface[col(x, y - 1)];
                glm::dvec3 n = glm::normalize(glm::cross(diagA, diagB));
                if (glm::dot(n, cornerDirs_[y * (C + 1) + x]) < 0.0) n = -n;
                smoothNormals_[y * (C + 1) + x] = glm::vec3(n);
            }
    }

    // The cave column of a wrapped column, keeping its tile alive for the rest of the build.
    CaveColumn caveColumn(const planet::Column& c) {
        const int ti = c.i / CaveTile::kSize, tj = c.j / CaveTile::kSize;
        for (const auto& t : tiles_)
            if (t->face == c.face && t->ti == ti && t->tj == tj) return t->column(c.i - ti * CaveTile::kSize, c.j - tj * CaveTile::kSize);
        std::shared_ptr<const CaveTile> holder;
        // Coarse levels only show cave mouths: tiles without ores, covering the layers near the surface.
        const CaveColumn out =
            terrain_.caves().column(c, holder, key_.level == 0 ? TileDetail::Full : TileDetail::Openings);
        tiles_.push_back(std::move(holder));
        return out;
    }

    // The rock type of a kRock cell (its centre layer at coarse levels).
    Block rockAt(int cx, int cy, int cz) {
        const int n = col(cx, cy);
        if (!strataReady_[n]) {
            strata_[n] = terrain_.strata(columns_[n], infos_[n]);
            strataReady_[n] = true;
        }
        const int layer = key_.level == 0 ? cz : static_cast<int>(std::floor((cz + 0.5) * sv_));
        return terrain_.stoneAt(strata_[n], heights_[n], std::min(layer, heights_[n] - Terrain::kSoilDepth - 1));
    }

    void fillVolume() {
        int hMin = heights_[0], hMax = heights_[0];
        for (int n = 0; n < P * P; ++n) {
            hMin = std::min(hMin, heights_[n]);
            hMax = std::max(hMax, std::max(heights_[n], infos_[n].water));
        }
        hMax = std::max(hMax, planet::kSeaLevel);
        if (key_.level == 0) hMax += kMaxLandPlant;  // plants (cacti) on the highest column
        for (const PlacedTree& pt : trees_) hMax = std::max(hMax, pt.base + kTreeMaxHeight);

        // Caves. Level 0: everything they carve, down to their lowest open cell. Level 1: only their openings,
        // the cells open straight up from the surface (ravines, cave mouths), so whole cave networks are not
        // meshed where nobody can see them.
        int caveLo = std::numeric_limits<int>::max();
        coarseCarves_.clear();
        if (key_.level == 0) {
            for (const CaveColumn& cc : caveCols_)
                for (const CaveRun* r = cc.begin; r != cc.end; ++r)
                    if (isCarvedBlock(r->block) && r->k0 < cc.h) {
                        caveLo = std::min<int>(caveLo, r->k0);
                        anyCarved_ = true;
                    }
        } else if (key_.level <= kMaxCaveLevel && terrain_.caves().enabled()) {
            for (int cy = -1; cy <= C; ++cy)
                for (int cx = -1; cx <= C; ++cx) {
                    const int n = col(cx, cy);
                    const CaveColumn cc = caveColumn(columns_[n]);
                    const int top = topCell(heights_[n], sv_);
                    // The sampled height can differ from the centre column's by a layer: allow for it at the top.
                    for (int cz = top - 1; cz > top - 120; --cz) {
                        const std::optional<Block> o = cc.at(static_cast<int>(std::floor((cz + 0.5) * sv_)));
                        if (o && isCarvedBlock(*o)) {
                            coarseCarves_.push_back({n, cz, *o});
                            caveLo = std::min(caveLo, cz);
                        } else if (cz < top - 2) {
                            break;
                        }
                    }
                }
        }

        std::shared_lock<std::shared_mutex> lock;
        if (key_.level == 0) {
            lock = std::shared_lock(terrain_.editLock());
            for (int n = 0; n < P * P; ++n) {
                edits_[n] = terrain_.editsFor(columns_[n]);
                if (edits_[n])
                    for (const auto& [k, b] : *edits_[n]) {
                        hMin = std::min(hMin, k);
                        hMax = std::max(hMax, k + 1);
                    }
            }
        }

        // Fully solid in every column, and strictly below every cell that can have an exposed face: the
        // lowest column's top solid cell (topCell(hMin) - 1), the cell under the lowest edit (k - 1) and under
        // the lowest carved cell. meshCells only visits zLo_ + 1 and up, so this must stay one below those.
        zLo_ = std::min(topCell(hMin, sv_), caveLo) - 2;
        zHi_ = planet::floorDiv(hMax, sv_) + 1;  // fully empty (or water) in every column
        volume_.assign(static_cast<size_t>(zHi_ - zLo_ + 1) * P * P, Block::Air);

        for (int cy = -1; cy <= C; ++cy) {
            for (int cx = -1; cx <= C; ++cx) {
                const int h = heights_[col(cx, cy)];
                const ColumnInfo& info = infos_[col(cx, cy)];
                const int top = topCell(h, sv_);
                // The top water cell of a frozen column shows the ice (at coarse levels too, so ice sheets
                // read as white from afar).
                auto water = [&](int cz) {
                    return info.ice && (cz + 1.5) * sv_ >= info.water ? Block::Ice : Block::Water;
                };
                for (int cz = zLo_; cz <= zHi_; ++cz) {
                    Block b;
                    if (cz < top) {
                        // The topmost solid cell shows the surface material; deeper cells their centre layer's.
                        const int layer = (cz == top - 1) ? h - 1 : static_cast<int>(std::floor((cz + 0.5) * sv_));
                        b = Terrain::generatedBlock(info, std::min(layer, h - 1));
                        if (b == Block::Stone && layer < h - Terrain::kSoilDepth) b = kRock;
                        // Tall coarse cells round shallow beds up to the water: show them as water.
                        if (key_.level > 0 && h < info.water && cz == top - 1) b = water(cz);
                    } else if (key_.level == 0) {
                        b = Terrain::generatedBlock(info, cz);
                    } else {
                        b = (cz + 0.5) * sv_ < info.water ? water(cz) : Block::Air;
                    }
                    cell(cx, cy, cz) = b;
                }
            }
        }

        // Cave overrides (carved cells, fluids, ores), before trees and plants, which check what they stand on.
        if (key_.level == 0) {
            for (int cy = -1; cy <= C; ++cy)
                for (int cx = -1; cx <= C; ++cx) {
                    const CaveColumn& cc = caveCols_[col(cx, cy)];
                    for (const CaveRun* r = cc.begin; r != cc.end; ++r)
                        for (int k = std::max<int>(r->k0, zLo_); k < std::min<int>(r->k1, std::min(cc.h, zHi_ + 1)); ++k)
                            cell(cx, cy, k) = r->block;
                }
        }
        for (const CoarseCarve& c : coarseCarves_)
            if (c.cz > zLo_ && c.cz < zHi_) volume_[(c.cz - zLo_) * P * P + c.n] = c.block;

        stampTrees();
        if (key_.level == 0) stampPlants();

        if (key_.level == 0)
            for (int cy = -1; cy <= C; ++cy)
                for (int cx = -1; cx <= C; ++cx)
                    if (edits_[col(cx, cy)])
                        for (const auto& [k, b] : *edits_[col(cx, cy)])
                            if (k >= zLo_ && k <= zHi_) cell(cx, cy, k) = b;
    }

    bool occludes(int cx, int cy, int cz) { return isOpaque(cell(cx, cy, cz)); }
    // Whether a block hides the faces of its neighbours. At full resolution leaves have gaps, so the faces
    // behind them (other leaves, the trunk) are drawn too.
    bool hidesFaces(Block b) const { return isOpaque(b) && !(key_.level == 0 && isTreeLeaves(b)); }

    // A flood-filled light volume over the node and kLightMargin columns around it (cx, cy in
    // [-kLightMargin, C + kLightMargin)), layers lo..hi. Opaque cells read kLightOpaque.
    struct LightGrid {
        std::vector<uint8_t> v;  // empty: not computed
        int lo = 0, hi = -1;
        uint8_t& at(int cx, int cy, int cz) {
            return v[(static_cast<size_t>(cz - lo) * kSkyEdge + (cy + kSkyMargin)) * kSkyEdge + (cx + kSkyMargin)];
        }
    };
    // Sky light of a cell: full above the grid (or with no grid), none below it.
    int skyAt(int cx, int cy, int cz) {
        if (sky_.v.empty() || cz > sky_.hi) return kMaxSky;
        if (cz < sky_.lo) return 0;
        const uint8_t v = sky_.at(cx, cy, cz);
        return v == kSkyOpaque ? 0 : v;
    }
    // Block light (lava) of a cell: none outside the grid.
    int blockLightAt(int cx, int cy, int cz) {
        if (blk_.v.empty() || cz > blk_.hi || cz < blk_.lo) return 0;
        const uint8_t v = blk_.at(cx, cy, cz);
        return v == kSkyOpaque ? 0 : v;
    }

    // What lies in the columns around the node, for the light volumes.
    struct LightColumn {
        planet::Column column;
        int h;
        const Terrain::ColumnEdits* edits;
        CaveColumn cave;
    };

    // Marks the opaque cells of a light grid's columns (and clears the rest to 0).
    void fillOpacity(LightGrid& g, const std::vector<LightColumn>& cols) {
        const int layers = g.hi - g.lo + 1;
        g.v.assign(static_cast<size_t>(layers) * kSkyEdge * kSkyEdge, 0);
        for (int y = 0; y < kSkyEdge; ++y)
            for (int x = 0; x < kSkyEdge; ++x) {
                const LightColumn& lc = cols[y * kSkyEdge + x];
                const int cx = x - kSkyMargin, cy = y - kSkyMargin;
                for (int cz = g.lo; cz < std::min(lc.h, g.hi + 1); ++cz) g.at(cx, cy, cz) = kSkyOpaque;
                for (const CaveRun* r = lc.cave.begin; r != lc.cave.end; ++r) {
                    if (!isCarvedBlock(r->block)) continue;
                    const uint8_t v = r->block == Block::Lava ? kSkyOpaque : 0;
                    for (int k = std::max<int>(r->k0, g.lo); k < std::min<int>(r->k1, std::min(lc.h, g.hi + 1)); ++k)
                        g.at(cx, cy, k) = v;
                }
                if (lc.edits)
                    for (const auto& [k, b] : *lc.edits)
                        if (k >= g.lo && k <= g.hi) g.at(cx, cy, k) = isOpaque(b) ? kSkyOpaque : 0;
            }
    }

    // Spreads light from every lit cell that borders a darker open one: one level less per step.
    static void floodLight(LightGrid& g) {
        const int layers = g.hi - g.lo + 1;
        constexpr int kSteps[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        const int strideZ = kSkyEdge * kSkyEdge;
        const int strides[6] = {1, -1, kSkyEdge, -kSkyEdge, strideZ, -strideZ};
        auto inside = [&](int x, int y, int z, int d) {
            const int nx = x + kSteps[d][0], ny = y + kSteps[d][1], nz = z + kSteps[d][2];
            return nx >= 0 && nx < kSkyEdge && ny >= 0 && ny < kSkyEdge && nz >= 0 && nz < layers;
        };
        thread_local std::vector<int> queue;
        queue.clear();
        for (int z = 0; z < layers; ++z)
            for (int y = 0; y < kSkyEdge; ++y)
                for (int x = 0; x < kSkyEdge; ++x) {
                    const int n = (z * kSkyEdge + y) * kSkyEdge + x;
                    const uint8_t v = g.v[n];
                    if (v < 2 || v == kSkyOpaque) continue;
                    for (int d = 0; d < 6; ++d)
                        if (inside(x, y, z, d) && g.v[n + strides[d]] < v - 1) {
                            queue.push_back(n);
                            break;
                        }
                }
        for (size_t head = 0; head < queue.size(); ++head) {
            const int n = queue[head];
            const int next = g.v[n] - 1;
            if (next <= 0) continue;
            const int x = n % kSkyEdge, y = (n / kSkyEdge) % kSkyEdge, z = n / strideZ;
            for (int d = 0; d < 6; ++d) {
                if (!inside(x, y, z, d)) continue;
                uint8_t& v = g.v[n + strides[d]];
                if (v == kSkyOpaque || v >= next) continue;
                v = static_cast<uint8_t>(next);
                queue.push_back(n + strides[d]);
            }
        }
    }

    // Flood-filled sky light and lava light of the full-resolution volume around this node. Terrain without
    // caves or edits is a heightmap, so every open cell sees the sky: nodes with neither in reach skip all of
    // this (skyAt then reads full light everywhere, blockLightAt none).
    void computeLight() {
        if (key_.level != 0) return;
        std::shared_lock lock(terrain_.editLock());
        std::vector<LightColumn>& cols = lightCols_;
        cols.assign(kSkyEdge * kSkyEdge, LightColumn{});
        bool edited = false;
        for (int y = 0; y < kSkyEdge; ++y)
            for (int x = 0; x < kSkyEdge; ++x) {
                LightColumn& lc = cols[y * kSkyEdge + x];
                lc.column = planet::wrapColumn(key_.face, i0_ + x - kSkyMargin, j0_ + y - kSkyMargin);
                lc.edits = terrain_.editsFor(lc.column);
                edited |= lc.edits != nullptr;
            }
        if (!edited && !anyCarved_) return;

        int lavaLo = std::numeric_limits<int>::max(), lavaHi = std::numeric_limits<int>::min();
        for (int y = 0; y < kSkyEdge; ++y)
            for (int x = 0; x < kSkyEdge; ++x) {
                LightColumn& lc = cols[y * kSkyEdge + x];
                const int cx = x - kSkyMargin, cy = y - kSkyMargin;
                const bool padded = cx >= -1 && cx <= C && cy >= -1 && cy <= C;
                lc.cave = padded ? caveCols_[col(cx, cy)] : caveColumn(lc.column);
                lc.h = lc.cave.h;
                for (const CaveRun* r = lc.cave.begin; r != lc.cave.end; ++r)
                    if (r->block == Block::Lava) {
                        lavaLo = std::min<int>(lavaLo, r->k0);
                        lavaHi = std::max<int>(lavaHi, r->k1 - 1);
                    }
            }

        // Whether a cell is open (sky passes): for the straight-down part of the sky light.
        auto open = [](const LightColumn& lc, int k) {
            if (lc.edits)
                for (const auto& [layer, b] : *lc.edits)
                    if (layer == k) return !isOpaque(b);
            if (k >= lc.h) return true;
            const std::optional<Block> o = lc.cave.at(k);
            return o && isCarvedBlock(*o) && *o != Block::Lava;
        };

        // Sky. Above sky_.hi everything counts as open sky. Light reaches at most kMaxSky cells past the lowest
        // cell open straight up to the sky, so the grid stops there (or at the bottom of this node's volume):
        // everything below is dark.
        int top = zHi_;
        for (const LightColumn& lc : cols)
            if (lc.edits)
                for (const auto& [k, b] : *lc.edits) top = std::max(top, k + 1);
        int lowestLit = top;
        for (const LightColumn& lc : cols) {
            int k = std::min(lc.h, top);
            while (k > zLo_ && open(lc, k - 1)) --k;
            lowestLit = std::min(lowestLit, k);
        }
        sky_.hi = top;
        sky_.lo = std::max(lowestLit - kMaxSky - 1, zLo_);
        if (sky_.lo > sky_.hi) sky_.lo = sky_.hi;
        fillOpacity(sky_, cols);
        for (int y = 0; y < kSkyEdge; ++y)
            for (int x = 0; x < kSkyEdge; ++x)
                for (int cz = sky_.hi; cz >= sky_.lo; --cz) {
                    uint8_t& v = sky_.at(x - kSkyMargin, y - kSkyMargin, cz);
                    if (v == kSkyOpaque) break;
                    v = kMaxSky;
                }
        floodLight(sky_);

        // Lava light: 15 in every lava cell, spreading through open cells.
        if (lavaLo <= lavaHi) {
            blk_.lo = std::max(lavaLo - kMaxSky - 1, zLo_);
            blk_.hi = std::min(lavaHi + kMaxSky + 1, zHi_);
            if (blk_.lo <= blk_.hi) {
                fillOpacity(blk_, cols);
                for (int y = 0; y < kSkyEdge; ++y)
                    for (int x = 0; x < kSkyEdge; ++x) {
                        const LightColumn& lc = cols[y * kSkyEdge + x];
                        for (const CaveRun* r = lc.cave.begin; r != lc.cave.end; ++r)
                            if (r->block == Block::Lava)
                                for (int k = std::max<int>(r->k0, blk_.lo); k < std::min<int>(r->k1, blk_.hi + 1); ++k) {
                                    bool edited = false;  // lava replaced by an edit gives no light
                                    if (lc.edits)
                                        for (const auto& [layer, b] : *lc.edits) edited |= layer == k && b != Block::Lava;
                                    if (!edited) blk_.at(x - kSkyMargin, y - kSkyMargin, k) = kMaxSky;
                                }
                    }
                floodLight(blk_);
            } else {
                blk_.v.clear();
            }
        }
    }

    // Smooth light per face corner: the mean over the open cells among the four around the corner in the
    // layer the face looks into (the same cells as the AO), so light fades across faces instead of stepping.
    template <typename LightAt>
    std::array<uint8_t, 4> cornerLight(int dir, int nx, int ny, int nz, LightAt lightAt) {
        const int axis = dir / 2;
        const int ta = (axis + 1) % 3, tb = (axis + 2) % 3;
        std::array<uint8_t, 4> out{};
        const int own = lightAt(nx, ny, nz);
        for (int c = 0; c < 4; ++c) {
            const int* o = kFaceCorners[dir][c];
            int da[3] = {0, 0, 0}, db[3] = {0, 0, 0};
            da[ta] = o[ta] ? 1 : -1;
            db[tb] = o[tb] ? 1 : -1;
            const bool s1 = occludes(nx + da[0], ny + da[1], nz + da[2]);
            const bool s2 = occludes(nx + db[0], ny + db[1], nz + db[2]);
            int sum = own, count = 1;
            if (!s1) sum += lightAt(nx + da[0], ny + da[1], nz + da[2]), ++count;
            if (!s2) sum += lightAt(nx + db[0], ny + db[1], nz + db[2]), ++count;
            if (!(s1 && s2) && !occludes(nx + da[0] + db[0], ny + da[1] + db[1], nz + da[2] + db[2]))
                sum += lightAt(nx + da[0] + db[0], ny + da[1] + db[1], nz + da[2] + db[2]), ++count;
            out[c] = static_cast<uint8_t>((sum * 8 + count / 2) / count);  // eighths of a level
        }
        return out;
    }
    std::array<uint8_t, 4> cornerSky(int dir, int nx, int ny, int nz) {
        if (sky_.v.empty()) return kFullSky;
        return cornerLight(dir, nx, ny, nz, [this](int x, int y, int z) { return skyAt(x, y, z); });
    }
    std::array<uint8_t, 4> cornerBlockLight(int dir, int nx, int ny, int nz) {
        if (blk_.v.empty()) return {};
        return cornerLight(dir, nx, ny, nz, [this](int x, int y, int z) { return blockLightAt(x, y, z); });
    }

    // Emits one water quad into `out` (as vertices). Corner z offsets select between the bottom and top layer (in blocks).
    // `flip` splits along the other diagonal. Textured quads get texture coordinates in blocks: on sides v
    // runs down from the top edge (so a block's top row lines up with its top), u left to right seen from
    // outside.
    void emitQuad(MeshData& out, int cx, int cy, int dir, double layerBottom, double layerTop,
                  const std::array<glm::u8vec4, 4>& colors, bool flip, BlockTex tex = BlockTex::None,
                  const std::array<glm::u8vec4, 4>& farColors = {},
                  const std::array<uint8_t, 4>& sky = kFullSky, const std::array<uint8_t, 4>& blockLight = {},
                  int8_t flags = 0) {
        glm::dvec3 p[4];
        for (int c = 0; c < 4; ++c) {
            const int* o = kFaceCorners[dir][c];
            const glm::dvec3& d = cornerDirs_[(cy + o[1]) * (C + 1) + (cx + o[0])];
            p[c] = d * (planet::kRadius + (o[2] ? layerTop : layerBottom)) - origin_;
        }
        const glm::vec3 normal = glm::vec3(glm::normalize(glm::cross(p[1] - p[0], p[3] - p[0])));

        const auto base = static_cast<uint32_t>(out.vertices.size());
        const auto height = static_cast<uint16_t>(std::lround(layerTop - layerBottom));
        const bool unlit = false;  // (water is not drawn into the shadow maps at all)
        const bool cutout = false;
        for (int c = 0; c < 4; ++c) {
            const glm::vec3 pf(p[c]);
            boundsMin_ = glm::min(boundsMin_, pf);
            boundsMax_ = glm::max(boundsMax_, pf);
            glm::u16vec2 uv{0};
            if (tex != BlockTex::None) {
                const int* o = kFaceCorners[dir][c];
                int u, v;
                switch (dir) {
                    case 0: u = o[1], v = -1; break;
                    case 1: u = 1 - o[1], v = -1; break;
                    case 2: u = 1 - o[0], v = -1; break;
                    case 3: u = o[0], v = -1; break;
                    default: u = o[0], v = o[1]; break;
                }
                uv.x = static_cast<uint16_t>(u * s_);
                uv.y = v >= 0 ? static_cast<uint16_t>(v * s_) : (o[2] ? uint16_t(0) : height);
            }
            const int* o = kFaceCorners[dir][c];
            glm::i8vec4 smooth = packNormal(smoothNormals_[(cy + o[1]) * (C + 1) + (cx + o[0])]);
            // Darkness: 0 in full sky light. Faces without any sky light at all (deep in caves) are marked
            // kVertexUnlit instead, so the shadow pass skips them: sunlight never reaches them, and the
            // ground above already casts the shadow they would.
            smooth.w = flags != 0 ? flags : unlit ? kVertexUnlit : static_cast<int8_t>(kMaxSky * 8 - sky[c]);
            glm::u8vec4 far = farColors[c];
            far.a = packFarAlpha(far.a != 0, blockLight[c]);
            out.vertices.push_back({pf, packNormal(normal, static_cast<int>(tex), cutout), colors[c], uv, smooth, far});
        }
        std::vector<uint32_t>& indices = out.indices;
        if (!flip)
            indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        else
            indices.insert(indices.end(), {base + 1, base + 2, base + 3, base + 1, base + 3, base});
    }

    // Depth band of a face (16 cells), for its cluster.
    uint32_t bandOf(double midLayer) const {
        const int band = static_cast<int>(std::floor((midLayer / sv_ - zLo_) / 16.0));
        return static_cast<uint32_t>(std::clamp(band, 0, 1023));
    }

    void pushFace(const TerrainFace& f, const glm::vec3 (&p)[4], const glm::vec3& normal, uint32_t segment,
                  uint32_t dirSlot, double midLayer) {
        PendingFace pf{f, (segment << 16) | (bandOf(midLayer) << 3) | dirSlot, p[0], p[0], normal};
        for (int c = 1; c < 4; ++c) {
            pf.lo = glm::min(pf.lo, p[c]);
            pf.hi = glm::max(pf.hi, p[c]);
        }
        boundsMin_ = glm::min(boundsMin_, pf.lo);
        boundsMax_ = glm::max(boundsMax_, pf.hi);
        pending_.push_back(pf);
    }

    static uint32_t packBytes(const std::array<uint8_t, 4>& b) {
        return uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
    }

    // A block face of cell (cx, cy) between two layers (in blocks), as a face record. ao: 0..3 per corner;
    // rgb: the colour, or with `biome` the scale of each corner's grass colour.
    void emitCubeFace(int cx, int cy, int dir, double layerBottom, double layerTop, FaceKind kind, BlockTex tex,
                      bool cutout, glm::u8vec3 rgb, bool biome, const std::array<int, 4>& ao, bool submerged,
                      glm::u8vec3 far, const std::array<uint8_t, 4>& sky, const std::array<uint8_t, 4>& blockLight,
                      bool flip) {
        glm::dvec3 p[4];
        glm::vec3 pf[4];
        for (int c = 0; c < 4; ++c) {
            const int* o = kFaceCorners[dir][c];
            const glm::dvec3& d = cornerDirs_[(cy + o[1]) * (C + 1) + (cx + o[0])];
            p[c] = d * (planet::kRadius + (o[2] ? layerTop : layerBottom)) - origin_;
            pf[c] = glm::vec3(p[c]);
        }
        const glm::vec3 normal = glm::vec3(glm::normalize(glm::cross(p[1] - p[0], p[3] - p[0])));
        // Faces without any sky light at all (deep in caves) are marked unlit and kept out of the shadow pass:
        // sunlight never reaches them, and the ground above already casts the shadow they would.
        const bool unlit = kind != FaceKind::Torch && sky[0] == 0 && sky[1] == 0 && sky[2] == 0 && sky[3] == 0;
        std::array<uint8_t, 4> dark;
        for (int c = 0; c < 4; ++c)
            dark[c] = unlit ? static_cast<uint8_t>(kVertexUnlit) : static_cast<uint8_t>(kMaxSky * 8 - sky[c]);
        const int bottom = static_cast<int>(std::lround(layerBottom));
        const int height = static_cast<int>(std::lround(layerTop - layerBottom));
        TerrainFace f{};
        f.w[0] = uint32_t(cx) | (uint32_t(cy) << 6) | (uint32_t(dir) << 12) | (uint32_t(flip) << 15) |
                 (uint32_t(kind) << 16) | (uint32_t(cutout) << 19) | (uint32_t(submerged) << 20) |
                 (uint32_t(biome) << 21) | (1u << 22);
        f.w[1] = uint32_t(uint16_t(int16_t(bottom))) | (uint32_t(std::min(height, 65535)) << 16);
        f.w[2] = uint32_t(tex == BlockTex::None ? 0 : static_cast<int>(tex) + 1) |
                 ((uint32_t(ao[0]) | (uint32_t(ao[1]) << 2) | (uint32_t(ao[2]) << 4) | (uint32_t(ao[3]) << 6)) << 8);
        f.w[3] = packRgb(rgb);
        f.w[4] = packBytes(dark);
        f.w[5] = packBytes(blockLight);
        f.w[6] = packRgb(far);
        f.w[7] = packSnorm3(normal);
        const uint32_t segment = cutout ? (unlit ? kSegNoShadow : kSegLeaves) : (unlit ? kSegUnlit : kSegLit);
        pushFace(f, pf, normal, segment, static_cast<uint32_t>(dir), 0.5 * (layerBottom + layerTop));
    }

    // A torch: a thin textured stick in the middle of a level-0 cell, every face drawn (it hides nothing and
    // nothing hides it). The shader builds its corners and texture coordinates (texels of torch.png).
    void emitTorch(int cx, int cy, int cz) {
        constexpr double kTexel = 1.0 / kTorchModelGrid;
        constexpr double half = kTorchTexelWidth * 0.5 * kTexel;
        const double lo[3] = {cx + 0.5 - half, cy + 0.5 - half, static_cast<double>(cz)};
        const double hi[3] = {cx + 0.5 + half, cy + 0.5 + half, cz + kTorchTexelHeight * kTexel};
        const auto layer = static_cast<int>(BlockTex::Torch);
        for (int dir = 0; dir < 6; ++dir) {
            glm::dvec3 p[4];
            glm::vec3 pf[4];
            for (int c = 0; c < 4; ++c) {
                const int* o = kFaceCorners[dir][c];
                const double u = o[0] ? hi[0] : lo[0], v = o[1] ? hi[1] : lo[1], k = o[2] ? hi[2] : lo[2];
                p[c] = planet::latticeToWorld(key_.face, i0_ + u, j0_ + v, k) - origin_;
                pf[c] = glm::vec3(p[c]);
            }
            const glm::vec3 normal = glm::vec3(glm::normalize(glm::cross(p[1] - p[0], p[3] - p[0])));
            TerrainFace f{};
            f.w[0] = uint32_t(cx) | (uint32_t(cy) << 6) | (uint32_t(dir) << 12) | (uint32_t(FaceKind::Torch) << 16);
            f.w[1] = uint32_t(uint16_t(int16_t(cz))) | (1u << 16);
            f.w[2] = uint32_t(layer + 1) | (0xffu << 8);
            f.w[3] = packRgb({255, 255, 255});
            f.w[7] = packSnorm3(normal);
            pushFace(f, pf, normal, kSegLit, static_cast<uint32_t>(dir), cz + 0.5);
        }
    }

    // A plant: two crossed cut-out quads through the cell, nudged off-centre per column, each drawn from both
    // sides. Lit with the planet's up (see mesh.frag), darkened a little at the foot where it meets the ground.
    void emitPlant(int cx, int cy, int cz, Block b) {
        const glm::vec2 off = terrain_.plantOffset(columns_[col(cx, cy)]);
        constexpr float kInset = 0.12f;
        const glm::vec3 up = glm::vec3(cellDir(cx, cy));
        const int layer = static_cast<int>(blockTexture(b, 0));
        glm::u8vec3 rgb{255};
        const bool biome = blockTinted(b) && blockTintFollowsBiome(b);
        if (blockTinted(b)) rgb = blockTint(b, glm::u8vec3(255));
        if (biome) cornerTint(cx, cy);  // the tint the shader reads (the cell's first corner)
        // Only plants that stand on the ground get the darker foot.
        const bool grounded = !isTallPlantUpper(b) && !(isWaterlogged(b) && isWaterlogged(cell(cx, cy, cz - 1)));
        const bool submerged = isWaterlogged(b);
        const std::array<uint8_t, 4> lava = cornerBlockLight(4, cx, cy, cz);
        const auto blockLight = static_cast<uint8_t>((lava[0] + lava[1] + lava[2] + lava[3]) / 4);
        const auto dark = static_cast<uint8_t>(kMaxSky * 8 - skyAt(cx, cy, cz) * 8);
        const auto offU = static_cast<int8_t>(std::lround(std::clamp(off.x / 0.2f, -1.0f, 1.0f) * 127.0f));
        const auto offV = static_cast<int8_t>(std::lround(std::clamp(off.y / 0.2f, -1.0f, 1.0f) * 127.0f));
        // The offset as the shader decodes it, so the bounds match the drawn quads.
        const float ou = offU / 127.0f * 0.2f, ov = offV / 127.0f * 0.2f;
        const double u0 = cx + kInset + ou, u1 = cx + 1.0 - kInset + ou;
        const double v0 = cy + kInset + ov, v1 = cy + 1.0 - kInset + ov;
        const uint32_t aoBits = grounded ? 0xf0u : 0xffu;  // corners 0, 1 at the foot: code 0 = darker
        const double quads[2][4] = {{u0, v0, u1, v1}, {u0, v1, u1, v0}};
        for (int q = 0; q < 2; ++q) {
            const double* c4 = quads[q];
            const glm::vec3 pf[4] = {
                glm::vec3(planet::latticeToWorld(key_.face, i0_ + c4[0], j0_ + c4[1], cz) - origin_),
                glm::vec3(planet::latticeToWorld(key_.face, i0_ + c4[2], j0_ + c4[3], cz) - origin_),
                glm::vec3(planet::latticeToWorld(key_.face, i0_ + c4[2], j0_ + c4[3], cz + 1.0) - origin_),
                glm::vec3(planet::latticeToWorld(key_.face, i0_ + c4[0], j0_ + c4[1], cz + 1.0) - origin_),
            };
            for (int back = 0; back < 2; ++back) {
                TerrainFace f{};
                f.w[0] = uint32_t(cx) | (uint32_t(cy) << 6) | (uint32_t(FaceKind::Plant) << 16) | (1u << 19) |
                         (uint32_t(submerged) << 20) | (uint32_t(biome) << 21) | (uint32_t(q) << 23) |
                         (uint32_t(back) << 24);
                f.w[1] = uint32_t(uint16_t(int16_t(cz))) | (1u << 16);
                f.w[2] = uint32_t(layer + 1) | (aoBits << 8) | (uint32_t(uint8_t(offU)) << 16) |
                         (uint32_t(uint8_t(offV)) << 24);
                f.w[3] = packRgb(rgb);
                f.w[4] = uint32_t(dark) * 0x01010101u;
                f.w[5] = uint32_t(blockLight) * 0x01010101u;
                f.w[7] = packSnorm3(up);
                pushFace(f, pf, up, kSegNoShadow, 6, cz + 0.5);
            }
        }
    }

    // Untextured blocks carry their colour in the record, tinted textures the biome tint, others white.
    // (nx, ny, nz): the cell the face looks into, which decides whether it is under water.
    void emitTerrainQuad(int cx, int cy, int dir, double layerBottom, double layerTop, Block b,
                         const std::array<int, 4>& ao,
                         const std::array<uint8_t, 4>& sky = kFullSky, const std::array<uint8_t, 4>& blockLight = {},
                         bool submerged = false, bool underground = false) {
        const BlockTex tex = blockTexture(b, dir);
        glm::u8vec3 rgb{255};
        bool biome = false;
        if (tex == BlockTex::None) {
            rgb = blockColor(b);
        } else if (blockTinted(b)) {
            rgb = blockTint(b, glm::u8vec3(255));
            biome = blockTintFollowsBiome(b);
            if (biome)  // make sure the corner table holds the tints the shader reads
                for (int c = 0; c < 4; ++c) cornerTint(cx + kFaceCorners[dir][c][0], cy + kFaceCorners[dir][c][1]);
        }
        // Trees, lava and the walls of caves fade to their own colour, not the surface's.
        const bool ownFar = isTreeLeaves(b) || isTreeLog(b) || isLava(b) || underground;
        const std::array<glm::u8vec4, 4> farCorners = ownFar ? treeFarColors(cx, cy, dir, b) : farColors(cx, cy, dir);
        glm::uvec3 sum(0);
        for (const glm::u8vec4& c : farCorners) sum += glm::uvec3(c);
        const glm::u8vec3 far((sum + 2u) / 4u);
        // Leaves are see-through at full resolution only: coarse leaf cells hide each other (see hidesFaces).
        const bool cutout = key_.level == 0 && isCutoutTexture(tex);
        // Split along the diagonal that keeps AO gradients symmetric.
        emitCubeFace(cx, cy, dir, layerBottom, layerTop, isLava(b) ? FaceKind::Lava : FaceKind::Cube, tex, cutout,
                     rgb, biome, ao, submerged, far, sky, blockLight, ao[0] + ao[2] < ao[1] + ao[3]);
    }

    // Greedy meshing of flat ground: neighbouring top faces at the same layer with the same block, colour and
    // light, and no ambient occlusion, become one face of up to kMaxMerge x kMaxMerge cells (record bits 25-27:
    // width - 1, bits 28-30: height - 1, in cells; terrain.glsl reads its far corners from the corner table).
    // Far colours may differ a little (they are per-cell averages); the merged face keeps the first one's.
    static constexpr int kMaxMerge = 8;
    void mergeTopFaces() {
        static const bool disabled = std::getenv("WORLDTHING_NO_GREEDY") != nullptr;  // A/B switch
        if (disabled) return;
        constexpr uint32_t kTopDir = 4;
        auto mergeable = [](const TerrainFace& f) {
            const uint32_t b = f.w[0];
            if (((b >> 12) & 7u) != kTopDir || ((b >> 16) & 7u) != uint32_t(FaceKind::Cube) || (b & (1u << 19)))
                return false;
            if (((f.w[2] >> 8) & 0xffu) != 0xffu) return false;  // ambient occlusion at some corner
            auto uniformBytes = [](uint32_t w) { return (w & 0xffu) * 0x01010101u == w; };
            return uniformBytes(f.w[4]) && uniformBytes(f.w[5]);
        };
        auto compatible = [](const TerrainFace& a, const TerrainFace& b) {
            constexpr uint32_t kPosBits = 0xfffu | (1u << 15);  // cx, cy, the diagonal flip
            if ((a.w[0] & ~kPosBits) != (b.w[0] & ~kPosBits)) return false;
            for (int i = 1; i <= 5; ++i)
                if (a.w[i] != b.w[i]) return false;
            for (int s = 0; s < 24; s += 8)
                if (std::abs(int((a.w[6] >> s) & 0xffu) - int((b.w[6] >> s) & 0xffu)) > 6) return false;
            return true;
        };
        // Candidates by (bottom layer, cy, cx); several layers can hold top faces in one column (overhangs).
        std::vector<std::pair<uint64_t, uint32_t>> cells;
        for (uint32_t n = 0; n < pending_.size(); ++n) {
            const TerrainFace& f = pending_[n].face;
            if (!mergeable(f)) continue;
            const uint64_t bottom = uint64_t(f.w[1] & 0xffffu);
            cells.emplace_back((bottom << 32) | (uint64_t((f.w[0] >> 6) & 63u) << 8) | (f.w[0] & 63u), n);
        }
        if (cells.size() < 2) return;
        // A merged face is flat between its far corners while the cells beside it follow the sphere: the gap
        // (the sagitta, (n s)^2 / 8R for n cells of s blocks) must stay under ~0.1 pixel from the nearest distance
        // a node of this level is drawn at (~32 s): n^2 s <= ~1450 at the default 70 degree FOV.
        const double cellBlocks = std::ldexp(1.0, key_.level);
        const int maxMerge = std::clamp(static_cast<int>(std::sqrt(1450.0 / cellBlocks)), 1, kMaxMerge);
        if (maxMerge == 1) return;
        std::sort(cells.begin(), cells.end());
        auto find = [&](uint64_t key) -> int64_t {
            const auto it = std::lower_bound(cells.begin(), cells.end(), std::make_pair(key, 0u));
            return it != cells.end() && it->first == key ? int64_t(it - cells.begin()) : -1;
        };
        std::vector<uint8_t> used(cells.size(), 0);
        std::vector<uint8_t> drop(pending_.size(), 0);
        for (size_t i = 0; i < cells.size(); ++i) {
            if (used[i]) continue;
            used[i] = 1;
            PendingFace& base = pending_[cells[i].second];
            const uint64_t layerKey = cells[i].first & ~0xffffull;
            const int cx = int(cells[i].first & 0xffu), cy = int((cells[i].first >> 8) & 0xffu);
            auto take = [&](int x, int y) -> int64_t {  // index into cells of a compatible, free cell, or -1
                if (x >= C || y >= C) return -1;
                const int64_t j = find(layerKey | (uint64_t(y) << 8) | uint64_t(x));
                return j >= 0 && !used[j] && compatible(base.face, pending_[cells[j].second].face) ? j : -1;
            };
            int w = 1, h = 1;
            while (w < maxMerge && take(cx + w, cy) >= 0) used[take(cx + w, cy)] = 1, ++w;
            for (; h < maxMerge; ++h) {
                bool rowOk = true;
                for (int x = cx; x < cx + w && rowOk; ++x) rowOk = take(x, cy + h) >= 0;
                if (!rowOk) break;
                for (int x = cx; x < cx + w; ++x) used[take(x, cy + h)] = 1;
            }
            if (w == 1 && h == 1) continue;
            for (int y = cy; y < cy + h; ++y)
                for (int x = cx; x < cx + w; ++x) {
                    if (x == cx && y == cy) continue;
                    const PendingFace& other = pending_[cells[find(layerKey | (uint64_t(y) << 8) | uint64_t(x))].second];
                    base.lo = glm::min(base.lo, other.lo);
                    base.hi = glm::max(base.hi, other.hi);
                    drop[cells[find(layerKey | (uint64_t(y) << 8) | uint64_t(x))].second] = 1;
                }
            base.face.w[0] = (base.face.w[0] & ~(0x3fu << 25)) | (uint32_t(w - 1) << 25) | (uint32_t(h - 1) << 28);
        }
        size_t out = 0;
        for (size_t n = 0; n < pending_.size(); ++n)
            if (!drop[n]) pending_[out++] = pending_[n];
        pending_.resize(out);
    }

    // Sorts the faces into clusters (by segment, depth band and direction) and fills the corner table.
    void finishTerrain() {
        out_.cellSize = s_;
        if (pending_.empty()) return;
        // Distinct keys, in order; faces then go out key by key (a counting sort: few keys, many faces).
        std::vector<std::pair<uint32_t, uint32_t>> keys;  // (key, count)
        uint32_t lastKey = ~0u;
        size_t lastSlot = 0;
        std::vector<uint32_t> slotOf(pending_.size());
        for (size_t n = 0; n < pending_.size(); ++n) {
            const uint32_t k = pending_[n].key;
            if (k != lastKey) {
                lastKey = k;
                lastSlot = keys.size();
                for (size_t i = 0; i < keys.size(); ++i)
                    if (keys[i].first == k) {
                        lastSlot = i;
                        break;
                    }
                if (lastSlot == keys.size()) keys.emplace_back(k, 0);
            }
            ++keys[lastSlot].second;
            slotOf[n] = static_cast<uint32_t>(lastSlot);
        }
        std::vector<uint32_t> order(keys.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<uint32_t>(i);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return keys[a].first < keys[b].first; });
        std::vector<uint32_t> start(keys.size());
        uint32_t at = 0;
        for (uint32_t slot : order) {
            start[slot] = at;
            at += keys[slot].second;
        }
        std::vector<uint32_t> sorted(pending_.size());
        {
            std::vector<uint32_t> next = start;
            for (size_t n = 0; n < pending_.size(); ++n) sorted[next[slotOf[n]]++] = static_cast<uint32_t>(n);
        }

        out_.faces.resize(pending_.size());
        for (size_t n = 0; n < sorted.size(); ++n) out_.faces[n] = pending_[sorted[n]].face;
        for (uint32_t seg = 0; seg <= kSegCount; ++seg) out_.segmentStart[seg] = 0;
        bool segSeen[kSegCount] = {};
        for (uint32_t slot : order) {
            const uint32_t key = keys[slot].first, seg = key >> 16;
            if (!segSeen[seg]) out_.segmentStart[seg] = start[slot], segSeen[seg] = true;
            const bool cone = (key & 7) != 6;
            for (uint32_t first = start[slot], end = start[slot] + keys[slot].second; first < end;) {
                const uint32_t count = std::min(end - first, kMaxClusterFaces);
                glm::vec3 lo(1e30f), hi(-1e30f), nsum(0.0f);
                for (uint32_t n = first; n < first + count; ++n) {
                    const PendingFace& pf = pending_[sorted[n]];
                    lo = glm::min(lo, pf.lo);
                    hi = glm::max(hi, pf.hi);
                    nsum += pf.normal;
                }
                TerrainCluster cl{};
                cl.center = (lo + hi) * 0.5f;
                cl.radius = glm::length(hi - lo) * 0.5f + 1e-3f;
                cl.firstFace = first;
                cl.faceCount = count;
                cl.segment = seg;
                cl.cosAngle = -2.0f;
                if (cone && glm::length(nsum) > 1e-6f) {
                    cl.axis = glm::normalize(nsum);
                    float minDot = 1.0f;
                    for (uint32_t n = first; n < first + count; ++n)
                        minDot = std::min(minDot, glm::dot(pending_[sorted[n]].normal, cl.axis));
                    cl.cosAngle = minDot - 1e-3f;  // margin for rounding
                }
                out_.clusters.push_back(cl);
                first += count;
            }
        }
        // Segments without faces start where the next one does.
        out_.segmentStart[kSegCount] = static_cast<uint32_t>(pending_.size());
        for (int seg = kSegCount - 1; seg >= 0; --seg)
            if (!segSeen[seg]) out_.segmentStart[seg] = out_.segmentStart[seg + 1];

        out_.corners.resize((C + 1) * (C + 1));
        for (int n = 0; n < (C + 1) * (C + 1); ++n) {
            TerrainCorner& tc = out_.corners[n];
            tc.base = glm::vec3(cornerDirs_[n] * planet::kRadius - origin_);
            tc.dir = glm::vec3(cornerDirs_[n]);
            tc.smooth = packSnorm3(smoothNormals_[n]);
            tc.tint = tintReady_[n] ? packRgb(tints_[n]) : 0;
        }
    }

    // The colour every face of a column fades to far away, per face corner: its surface block's average
    // colour, top and sides mixed as a slope of the smoothed normal's steepness shows them (cos^2 : sin^2).
    // The surface block, not the face's own, so exposed layers below it (dirt under a stone slope) do not
    // stripe distant hillsides either.
    // Gamma 2.2 conversions through tables (they run per face corner): 8-bit to linear exactly, linear to 8-bit
    // to within one step.
    static constexpr int kSrgbSteps = 4096;
    static const std::array<float, 256>& linearTable() {
        static const auto table = [] {
            std::array<float, 256> t{};
            for (int n = 0; n < 256; ++n) t[n] = std::pow(n / 255.0f, 2.2f);
            return t;
        }();
        return table;
    }
    static uint8_t srgbByte(float linear) {
        static const auto table = [] {
            std::array<uint8_t, kSrgbSteps + 1> t{};
            for (int n = 0; n <= kSrgbSteps; ++n)
                t[n] = static_cast<uint8_t>(std::lround(std::pow(n / float(kSrgbSteps), 1.0f / 2.2f) * 255.0f));
            return t;
        }();
        return table[static_cast<int>(std::clamp(linear, 0.0f, 1.0f) * kSrgbSteps + 0.5f)];
    }
    static glm::u8vec4 toSrgb8(const glm::vec3& linear) {
        return {srgbByte(linear.r), srgbByte(linear.g), srgbByte(linear.b), 255};
    }
    static glm::vec3 toLinear(glm::u8vec3 c) {
        const std::array<float, 256>& t = linearTable();
        return {t[c.r], t[c.g], t[c.b]};
    }

    // Linear mean colour of a tinted or plain face texture.
    glm::vec3 faceMean(Block b, int dir, glm::u8vec3 grass) {
        const BlockTex t = blockTexture(b, dir);
        if (t == BlockTex::None) return toLinear(blockColor(b));
        const glm::vec4 m = blockTextureMeans()[static_cast<size_t>(t)];
        const glm::vec3 tint = blockTinted(b) ? toLinear(blockTint(b, grass)) : glm::vec3(1.0f);
        if (isCutoutTexture(t)) return glm::vec3(m) * tint;  // alpha is coverage; the tint covers it all
        return glm::vec3(m) * glm::mix(glm::vec3(1.0f), tint, m.a);
    }

    // Far colour of a tree face: its own texture's mean (trees are not part of the slope).
    std::array<glm::u8vec4, 4> treeFarColors(int cx, int cy, int dir, Block b) {
        if (!blockTinted(b)) {  // the same at every corner: worked out once per block and direction
            static const auto table = [] {
                std::array<std::array<glm::u8vec4, 6>, static_cast<size_t>(Block::Count)> t{};
                for (int n = 0; n < static_cast<int>(Block::Count); ++n)
                    for (int d = 0; d < 6; ++d) {
                        const Block blk = static_cast<Block>(n);
                        const BlockTex tex = blockTexture(blk, d);
                        const glm::vec3 lin = tex == BlockTex::None ? toLinear(blockColor(blk))
                                                                    : glm::vec3(blockTextureMeans()[static_cast<size_t>(tex)]);
                        t[n][d] = toSrgb8(lin);
                    }
                return t;
            }();
            const glm::u8vec4 c = table[static_cast<size_t>(b)][dir];
            return {c, c, c, c};
        }
        std::array<glm::u8vec4, 4> out;
        for (int c = 0; c < 4; ++c) {
            const int x = cx + kFaceCorners[dir][c][0], y = cy + kFaceCorners[dir][c][1];
            out[c] = toSrgb8(faceMean(b, dir, blockTintFollowsBiome(b) ? cornerTint(x, y) : glm::u8vec3(255)));
        }
        return out;
    }

    // The biome of the wooded column at a cell corner (corner indices 0..C): the first of the four columns that
    // share it with ground trees grow on.
    Biome cornerBiome(int x, int y) const {
        for (int dy = -1; dy <= 0; ++dy)
            for (int dx = -1; dx <= 0; ++dx) {
                const ColumnInfo& info = infos_[col(x + dx, y + dy)];
                if (info.h >= info.water && (info.top == Block::Grass || info.top == Block::Podzol)) return info.biome;
            }
        return infos_[col(x, y)].biome;
    }

    // Expected canopy cover at a cell corner (corner indices 0..C), computed on first use.
    float cornerForest(int x, int y) {
        const int idx = y * (C + 1) + x;
        if (forest_[idx] < 0.0f)
            forest_[idx] = static_cast<float>(terrain_.forestCover(cornerDirs_[idx], cornerBiome(x, y)));
        return forest_[idx];
    }

    std::array<glm::u8vec4, 4> farColors(int cx, int cy, int dir) {
        const ColumnInfo& info = infos_[col(cx, cy)];
        const Block surface = info.top;
        const std::vector<glm::vec4>& means = blockTextureMeans();
        auto mean = [&](int faceDir) {
            const BlockTex t = blockTexture(surface, faceDir);
            if (t != BlockTex::None) return means[static_cast<size_t>(t)];
            return glm::vec4(toLinear(blockColor(surface)), 0.0f);
        };
        const glm::vec4 top = mean(4), side = mean(0);
        std::array<glm::u8vec4, 4> out;
        for (int c = 0; c < 4; ++c) {
            const int x = cx + kFaceCorners[dir][c][0], y = cy + kFaceCorners[dir][c][1];
            const glm::vec3 tint = blockTinted(surface) ? toLinear(cornerTint(x, y)) : glm::vec3(1.0f);
            const float up = std::max(0.0f, glm::dot(smoothNormals_[y * (C + 1) + x], glm::vec3(cornerDirs_[y * (C + 1) + x])));
            const glm::vec3 t = glm::vec3(top) * glm::mix(glm::vec3(1.0f), tint, top.a);
            const glm::vec3 s = glm::vec3(side) * glm::mix(glm::vec3(1.0f), tint, side.a);
            glm::vec3 linear = glm::mix(s, t, up * up);
            // Forests: the canopy covers part of the grass. Close up the trees themselves show it; far away
            // (and on coarse levels without trees) this keeps woods reading as darker green.
            if (surface == Block::Grass || surface == Block::Podzol || surface == Block::CoarseDirt ||
                surface == Block::SnowyGrass) {
                const float cover = cornerForest(x, y);
                if (cover > 0.0f)
                    linear = glm::mix(linear, faceMean(Terrain::canopyLeaves(info.biome), 4, cornerTint(x, y)), cover);
            }
            out[c] = toSrgb8(linear);
        }
        return out;
    }

    // Biome tint at a cell corner (corner indices 0..C), from the mean height of the four columns that
    // share it. Per corner, so tints blend smoothly across blocks. Computed on first use: only grass needs it.
    glm::u8vec3 cornerTint(int x, int y) {
        const int idx = y * (C + 1) + x;
        if (!tintReady_[idx]) {
            double h = 0.0;
            for (int dy = -1; dy <= 0; ++dy)
                for (int dx = -1; dx <= 0; ++dx) h += heights_[col(x + dx, y + dy)];
            tints_[idx] = terrain_.grassTint(cornerDirs_[idx], h * 0.25);
            tintReady_[idx] = true;
        }
        return tints_[idx];
    }

    // Water depth below sea level at a cell corner (corner indices 0..C): the mean over the four columns
    // that share it, with land counting as 0, so depth reaches 0 exactly along the shoreline.
    float cornerDepth(int x, int y) const {
        float sum = 0.0f;
        for (int dy = -1; dy <= 0; ++dy)
            for (int dx = -1; dx <= 0; ++dx)
                sum += static_cast<float>(std::max(0, infos_[col(x + dx, y + dy)].water - heights_[col(x + dx, y + dy)]));
        return sum * 0.25f;
    }

    // Water vertices carry their depth (r, in quarter blocks) for colour, transparency and shore foam, and
    // g = 255 on water inside the ground (caves): no waves, no foam, its depth counted down to its floor.
    void emitWaterQuad(int cx, int cy, int cz, int dir, double layerBottom, double layerTop) {
        const int* d = kDirs[dir];
        const int nx = cx + d[0], ny = cy + d[1], nz = cz + d[2];
        const bool cave = cz * sv_ < heights_[col(cx, cy)];
        std::array<glm::u8vec4, 4> colors;
        float caveDepth = 0.0f;
        if (cave) {
            int z = cz;
            while (z > zLo_ && isWater(cell(cx, cy, z - 1)) && cz - z < 60) --z;
            caveDepth = static_cast<float>((cz - z + 1) * sv_);
        }
        for (int c = 0; c < 4; ++c) {
            const int* o = kFaceCorners[dir][c];
            const float depth = cave ? caveDepth : cornerDepth(cx + o[0], cy + o[1]);
            colors[c] = {static_cast<uint8_t>(std::min(depth * 4.0f, 255.0f)), cave ? 255 : 0, 0, 255};
        }
        emitQuad(water_, cx, cy, dir, layerBottom, layerTop, colors, false, BlockTex::None, {},
                 cornerSky(dir, nx, ny, nz), cornerBlockLight(dir, nx, ny, nz));
    }

    // The layer ranges of a column that can hold a visible face: at level 0 cells buried in rock on every side
    // (most of a deep cave node's volume) are skipped without looking at their neighbours.
    void meshRanges(int cx, int cy, std::vector<std::pair<int, int>>& out) {
        out.clear();
        if (key_.level != 0) {
            out.emplace_back(zLo_ + 1, zHi_);
            return;
        }
        constexpr int kNear[5][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        int hMin = heights_[col(cx, cy)];
        for (const auto& d : kNear) {
            const int n = col(cx + d[0], cy + d[1]);
            hMin = std::min(hMin, heights_[n]);
            const CaveColumn& cc = caveCols_[n];
            for (const CaveRun* r = cc.begin; r != cc.end; ++r)
                if (isCarvedBlock(r->block)) out.emplace_back(r->k0 - 1, r->k1 + 1);
            if (edits_[n])
                for (const auto& [k, b] : *edits_[n]) out.emplace_back(k - 1, k + 2);
        }
        out.emplace_back(hMin - 1, zHi_);  // the surface and everything above it
        std::sort(out.begin(), out.end());
        size_t m = 0;
        for (size_t i = 1; i < out.size(); ++i) {
            if (out[i].first <= out[m].second) out[m].second = std::max(out[m].second, out[i].second);
            else out[++m] = out[i];
        }
        out.resize(m + 1);
        for (auto& [lo, hi] : out) lo = std::max(lo, zLo_ + 1), hi = std::min(hi, zHi_);
    }

    void meshCells() {
        std::vector<std::pair<int, int>> ranges;
        for (int cy = 0; cy < C; ++cy)
            for (int cx = 0; cx < C; ++cx) {
                meshRanges(cx, cy, ranges);
                for (const auto& [lo, hi] : ranges)
                    for (int cz = lo; cz < hi; ++cz) meshCell(cx, cy, cz);
            }
    }

    void meshCell(int cx, int cy, int cz) {
        Block b = cell(cx, cy, cz);
        if (b == Block::Air) return;
        const double bottom = static_cast<double>(cz) * sv_, top = static_cast<double>(cz + 1) * sv_;

        if (b == Block::Torch) {
            emitTorch(cx, cy, cz);
            return;
        }
        if (isPlant(b)) emitPlant(cx, cy, cz, b);
        if (isWater(b)) {
            // Only faces open to the air: the surface, and walls of holes dug next to the sea. Sea
            // plants stand in water, so their cells are water too.
            for (int dir = 0; dir < 6; ++dir) {
                const Block n = cell(cx + kDirs[dir][0], cy + kDirs[dir][1], cz + kDirs[dir][2]);
                if (!isOpaque(n) && !isWater(n)) emitWaterQuad(cx, cy, cz, dir, bottom, top);
            }
            return;
        }
        if (isPlant(b)) return;

        bool resolved = b != kRock;
        for (int dir = 0; dir < 6; ++dir) {
            const int nx = cx + kDirs[dir][0], ny = cy + kDirs[dir][1], nz = cz + kDirs[dir][2];
            const Block n = cell(nx, ny, nz);
            if (hidesFaces(n)) continue;
            if (!resolved) b = rockAt(cx, cy, cz), resolved = true;
            // Looking into a cell below its column's surface: a cave wall.
            const bool underground = nz * sv_ < heights_[col(nx, ny)] - 1;
            emitTerrainQuad(cx, cy, dir, bottom, top, b, ambientOcclusion(dir, nx, ny, nz),
                            cornerSky(dir, nx, ny, nz), cornerBlockLight(dir, nx, ny, nz), isWater(n),
                            underground);
        }
    }

    // Classic per-corner voxel AO from the three cells around each corner in the layer the face looks into.
    std::array<int, 4> ambientOcclusion(int dir, int nx, int ny, int nz) {
        const int axis = dir / 2;
        const int ta = (axis + 1) % 3, tb = (axis + 2) % 3;
        std::array<int, 4> ao{};
        for (int c = 0; c < 4; ++c) {
            const int* o = kFaceCorners[dir][c];
            int da[3] = {0, 0, 0}, db[3] = {0, 0, 0};
            da[ta] = o[ta] ? 1 : -1;
            db[tb] = o[tb] ? 1 : -1;
            const bool s1 = occludes(nx + da[0], ny + da[1], nz + da[2]);
            const bool s2 = occludes(nx + db[0], ny + db[1], nz + db[2]);
            const bool corner = occludes(nx + da[0] + db[0], ny + da[1] + db[1], nz + da[2] + db[2]);
            ao[c] = (s1 && s2) ? 0 : 3 - (int(s1) + int(s2) + int(corner));
        }
        return ao;
    }

    // Each border column gets one outward wall hanging below the lower of its own and its neighbour's
    // surface. It is buried when the neighbouring node lines up, and fills the crack when a neighbour of
    // a different LOD level sits lower.
    //
    // The wall is only emitted where this node sees the neighbouring cell as solid. Where the neighbour is
    // open (a player dug next to the border), the real side face of this node's cell is drawn in the same
    // plane, and a skirt there would z-fight with it and show up as a wall in the dug-out hole.
    void meshSkirts() {
        const double depth = 4.0 * s_ + 2.0;
        auto neighbourSolid = [&](int nx, int ny, int cz) { return cz <= zLo_ || isSolid(cell(nx, ny, cz)); };
        auto skirt = [&](int cx, int cy, int nx, int ny, int dir) {
            const int h = heights_[col(cx, cy)];
            const int topZ = std::min(topCell(h, sv_), topCell(heights_[col(nx, ny)], sv_));
            const double bottom = static_cast<double>(topZ) * sv_ - depth;
            const int zBottom = static_cast<int>(std::floor(bottom / sv_));  // lowest cell the skirt reaches
            // Skirts reach far below the surface: grass shows the dirt under it rather than its side
            // texture repeated down the wall.
            const ColumnInfo& info = infos_[col(cx, cy)];
            Block material = info.top;
            if (material == Block::Grass || material == Block::SnowyGrass || material == Block::Podzol) material = info.soil;
            if (info.biome == Biome::Badlands) material = Block::Terracotta;

            int runEnd = topZ;  // one past the top cell of the current solid run
            for (int cz = topZ - 1; cz >= zBottom - 1; --cz) {
                if (cz >= zBottom && neighbourSolid(nx, ny, cz)) continue;
                if (runEnd > cz + 1)
                    emitTerrainQuad(cx, cy, dir, std::max(bottom, static_cast<double>(cz + 1) * sv_),
                                    static_cast<double>(runEnd) * sv_, material, {3, 3, 3, 3});
                runEnd = cz;
            }
        };
        for (int t = 0; t < C; ++t) {
            skirt(C - 1, t, C, t, 0);
            skirt(0, t, -1, t, 1);
            skirt(t, C - 1, t, C, 2);
            skirt(t, 0, t, -1, 3);
        }
    }

    const Terrain& terrain_;
    NodeKey key_;
    int s_ = 1, sv_ = 1, i0_ = 0, j0_ = 0;
    int zLo_ = 0, zHi_ = 0;

    std::array<int, P * P> heights_{};
    std::array<ColumnInfo, P * P> infos_{};
    std::array<glm::dvec3, P * P> cellDirs_{};
    std::array<planet::Column, P * P> columns_{};
    std::array<const Terrain::ColumnEdits*, P * P> edits_{};
    std::array<CaveColumn, P * P> caveCols_{};  // level 0
    std::vector<std::shared_ptr<const CaveTile>> tiles_;  // keeps the cave columns' tiles alive
    bool anyCarved_ = false;  // level 0: caves open up somewhere in the padded columns
    struct CoarseCarve {
        int n, cz;
        Block block;
    };
    std::vector<CoarseCarve> coarseCarves_;  // level 1: cave openings
    std::array<Strata, P * P> strata_{};
    std::array<bool, P * P> strataReady_{};
    std::vector<Block> volume_;
    LightGrid sky_;  // empty: full sky light everywhere
    LightGrid blk_;  // empty: no block light

    std::array<glm::dvec3, (C + 1) * (C + 1)> cornerDirs_{};
    std::array<glm::vec3, (C + 1) * (C + 1)> smoothNormals_{};
    std::array<glm::u8vec3, (C + 1) * (C + 1)> tints_{};
    std::array<bool, (C + 1) * (C + 1)> tintReady_{};
    std::array<float, (C + 1) * (C + 1)> forest_ = [] {
        std::array<float, (C + 1) * (C + 1)> a;
        a.fill(-1.0f);
        return a;
    }();
    struct PlacedTree {
        int lx, ly;  // trunk column relative to the node's first column (unwrapped)
        int base;    // layer of the trunk foot in this node (coarse levels: on the coarse ground)
        Tree tree;
    };
    std::vector<PlacedTree> trees_;
    std::vector<CellTree> treeCells_;  // level 0: tree grid cells already evaluated
    std::vector<LightColumn> lightCols_;
    glm::dvec3 origin_{0.0};

    // Terrain faces as they are emitted, with what finishTerrain needs to sort them into clusters.
    struct PendingFace {
        TerrainFace face;
        uint32_t key;  // segment << 16 | depth band << 3 | direction slot (6: no normal cone)
        glm::vec3 lo, hi;  // bounds of its corners
        glm::vec3 normal;
    };

    // Per-thread buffers handed from one build to the next (see the constructor).
    struct Scratch {
        std::vector<Block> volume;
        std::vector<CellTree> treeCells;
        std::vector<PlacedTree> trees;
        std::vector<CoarseCarve> coarseCarves;
        std::vector<uint8_t> sky, blk;
        std::vector<LightColumn> lightCols;
        std::vector<PendingFace> pending;
        size_t faces = 0;  // the last builds' face count, to reserve for the next
    };
    static Scratch& scratch() {
        thread_local Scratch s;
        return s;
    }

    std::vector<PendingFace> pending_;
    TerrainMesh out_;
    MeshData water_;
    glm::vec3 boundsMin_{1e30f}, boundsMax_{-1e30f};
};

}  // namespace

NodeMesh buildNodeMesh(const Terrain& terrain, NodeKey key, uint64_t generation) {
    return Builder(terrain, key).build(generation);
}
