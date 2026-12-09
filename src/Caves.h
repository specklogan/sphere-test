#pragma once

#include "Terrain.h"

#include <array>
#include <atomic>
#include <climits>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

// Underground features: Minecraft (pre-1.7) style worm caves and ravines, ore veins and rock blobs, with static
// lava and water filling the low parts of some caves.
//
// Features are generated per region (16 x 16 columns of a face, a Minecraft chunk) from a hash of its
// coordinates, as carve primitives (ellipsoids along each worm). They are applied per tile (32 x 32 columns,
// one level-0 LOD node) by gathering every region whose features can reach the tile, past face edges too:
// primitives live in their region's face coordinates and are projected through planet space onto the tile's
// face. Tiles are cached; each holds its columns' heights and the layers its features override, as sorted runs.

// Layers [k0, k1) of a column replaced by `block` (Air for carved, Water or Lava, an ore or a rock blob).
struct CaveRun {
    int16_t k0, k1;
    Block block;
};

// One column of a tile: its height and its runs (sorted, disjoint).
struct CaveColumn {
    int h = 0;
    ColumnInfo info;
    const CaveRun* begin = nullptr;
    const CaveRun* end = nullptr;
    std::optional<Block> at(int k) const {
        for (const CaveRun* r = begin; r != end; ++r) {
            if (k < r->k0) return std::nullopt;
            if (k < r->k1) return r->block;
        }
        return std::nullopt;
    }
    // Lowest and highest layers carved open (air or a fluid) in this column; lo > hi if none.
    bool anyOpen() const;
};

// Carved: open space (air, water or lava) rather than an ore or blob.
inline bool isCarvedBlock(Block b) { return b == Block::Air || b == Block::Water || b == Block::Lava; }

// How much of the underground a tile holds. Full: everything. Openings: only carved space (no ores or rock blobs,
// which never override it) in the top layers, enough for coarse LOD levels that only show cave mouths, and for
// column heights and whether the ground is carved. A Full tile answers Openings requests too.
enum class TileDetail : uint8_t { Full, Openings };
inline constexpr int kOpeningsDepth = 200;  // layers below the tile's lowest column an Openings tile covers

struct CaveTile {
    static constexpr int kSize = planet::kChunkSize;
    int face = 0, ti = 0, tj = 0;
    TileDetail detail = TileDetail::Full;
    std::array<int, kSize * kSize> heights{};
    std::array<ColumnInfo, kSize * kSize> infos{};  // the columns' biome, ground and water
    std::array<uint32_t, kSize * kSize + 1> runStart{};
    std::vector<CaveRun> runs;
    int openLo = INT_MAX, openHi = INT_MIN;  // layer range of carved runs
    // Openings tiles: heights with a one-column border (wrapped), reused by the tile's Full version.
    std::array<int, (kSize + 2) * (kSize + 2)> paddedHeights{};
    bool hasLava = false;
    CaveColumn column(int li, int lj) const {
        const int n = lj * kSize + li;
        return {heights[n], infos[n], runs.data() + runStart[n], runs.data() + runStart[n + 1]};
    }
};

class Caves {
public:
    Caves(const Terrain& terrain, uint32_t seed, bool enabled);
    ~Caves();

    static constexpr int kRegion = 16;  // columns per region edge

    // The tile holding columns [ti * 32, ti * 32 + 32) x [tj * 32, ...) of a face, built on first use.
    std::shared_ptr<const CaveTile> tile(int face, int ti, int tj, TileDetail detail = TileDetail::Full) const;
    // A wrapped column's view. `holder` keeps its tile alive while the view is used.
    CaveColumn column(const planet::Column& c, std::shared_ptr<const CaveTile>& holder,
                      TileDetail detail = TileDetail::Full) const;
    // Override at a wrapped column's layer, through a small per-thread cache of recent tiles.
    std::optional<Block> at(const planet::Column& c, int k) const;
    // Whether a wrapped column's layer is carved open (air or a fluid), for layers near the surface (within
    // kOpeningsDepth of the lowest column around): cheaper than at, as it never needs ores.
    bool carvedAt(const planet::Column& c, int k) const;
    // columnHeight and the column's info, cached in the tiles.
    int height(const planet::Column& c) const;
    ColumnInfo info(const planet::Column& c) const;

    bool enabled() const { return enabled_; }
    struct Stats {
        uint64_t tiles;
        double buildMs;  // total
    };
    Stats stats() const { return {tilesBuilt_.load(), static_cast<double>(buildNs_.load()) * 1e-6}; }

    struct Prim;
    struct Region;

private:
    std::shared_ptr<const CaveTile> buildTile(int face, int ti, int tj, TileDetail detail) const;
    std::shared_ptr<const CaveTile> findOrBuildTile(int face, int ti, int tj, TileDetail detail, bool build) const;
    std::shared_ptr<const Region> region(int face, int rx, int ry) const;
    std::shared_ptr<const Region> buildRegion(int face, int rx, int ry) const;
    const CaveTile& cachedTile(const planet::Column& c, TileDetail detail) const;  // via the thread-local cache

    const Terrain& terrain_;
    uint32_t seed_;
    bool enabled_;
    uint64_t instance_;  // tells this instance's thread-local cache entries apart

    struct TileEntry {
        std::shared_future<std::shared_ptr<const CaveTile>> tile;
        uint64_t lastUse = 0;
    };
    // Sharded by key, so workers fetching different tiles rarely contend for one lock (and an eviction scan
    // holds up only its own shard).
    static constexpr size_t kTileShards = 16;
    struct TileShard {
        std::mutex mutex;
        std::unordered_map<uint64_t, TileEntry> tiles;
        uint64_t useClock = 0;
    };
    mutable std::array<TileShard, kTileShards> tileShards_;

    mutable std::mutex regionMutex_;
    mutable std::unordered_map<uint64_t, std::shared_ptr<const Region>> regions_;

    mutable std::atomic<uint64_t> tilesBuilt_{0}, buildNs_{0};
};
