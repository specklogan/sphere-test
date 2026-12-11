#pragma once

#include "Planet.h"

#include <glm/glm.hpp>

#include <array>
#include <memory>
#include <set>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

enum class Block : uint8_t {
    Air, Stone, Dirt, Grass, Sand, Snow, Water, Planks, Torch,
    OakLog, OakLeaves, BirchLog, BirchLeaves, SpruceLog, SpruceLeaves,
    Lava,  // static: no flow; drawn opaque and self-lit, does not collide
    // Stone types (Lava .. TinOre and the plants must stay in step with BlockTex: see BlockTextures.h)
    Sandstone, Limestone, Shale, Conglomerate,  // sedimentary, near the surface
    Slate, Marble,                              // metamorphic, middle depths
    Granite, Diorite,                           // intrusions (blobs)
    Basalt, Gabbro,                             // deep igneous
    CoalOre, IronOre, CopperOre, TinOre,
    // Plants (keep contiguous, ShortGrass .. KelpTop): crossed cut-out quads that neither collide nor hide faces.
    ShortGrass, Fern, TallGrassLower, TallGrassUpper,
    RedFlower, YellowFlower, BlueFlower, WhiteFlower, PurpleFlower,
    SunflowerLower, SunflowerUpper, DeadBush,
    Seagrass, Kelp, KelpTop,  // underwater: these cells count as water too
    DryGrass, Bush, ReedsLower, ReedsUpper,  // more land plants (still part of the ShortGrass .. ReedsUpper run)
    // Biome ground
    RedSand, Gravel, Mud, Clay, Podzol, CoarseDirt, SnowyGrass, Ice, PackedIce,
    Terracotta, TerracottaOrange, TerracottaRed, TerracottaYellow, TerracottaWhite, TerracottaBrown,
    Cactus,
    JungleLog, JungleLeaves, AcaciaLog, AcaciaLeaves,
    Count
};

inline bool isPlant(Block b) { return b >= Block::ShortGrass && b <= Block::ReedsUpper; }
inline bool isWaterlogged(Block b) { return b >= Block::Seagrass && b <= Block::KelpTop; }
// Water, or a sea plant standing in it.
inline bool isWater(Block b) { return b == Block::Water || isWaterlogged(b); }
// Lower and upper halves of two-block plants.
inline bool isTallPlantLower(Block b) {
    return b == Block::TallGrassLower || b == Block::SunflowerLower || b == Block::ReedsLower;
}
inline bool isTallPlantUpper(Block b) {
    return b == Block::TallGrassUpper || b == Block::SunflowerUpper || b == Block::ReedsUpper;
}

inline bool isLava(Block b) { return b == Block::Lava; }
// A liquid the player swims in.
inline bool isFluid(Block b) { return isWater(b) || isLava(b); }

// Solid: collides and hides the faces of its neighbours. Torches are neither, but the crosshair still hits them.
// Lava is not solid (it is swum through) but opaque (see isOpaque).
inline bool isSolid(Block b) {
    return b != Block::Air && b != Block::Water && b != Block::Torch && b != Block::Lava && !isPlant(b);
}
// Hides the faces of its neighbours and blocks light: the solid blocks and lava.
inline bool isOpaque(Block b) { return isSolid(b) || isLava(b); }
// Generated rock below the dirt: the generic stone, the stone types and the ores.
inline bool isRock(Block b) { return b == Block::Stone || (b >= Block::Sandstone && b <= Block::TinOre); }
inline bool isTargetable(Block b) { return isSolid(b) || b == Block::Torch || isPlant(b); }
inline bool isTreeLeaves(Block b) {
    return b == Block::OakLeaves || b == Block::BirchLeaves || b == Block::SpruceLeaves || b == Block::JungleLeaves ||
           b == Block::AcaciaLeaves;
}
inline bool isTreeLog(Block b) {
    return b == Block::OakLog || b == Block::BirchLog || b == Block::SpruceLog || b == Block::JungleLog ||
           b == Block::AcaciaLog;
}
inline bool isTerracotta(Block b) { return b >= Block::Terracotta && b <= Block::TerracottaBrown; }
glm::u8vec3 blockColor(Block b);  // sRGB-encoded albedo

enum class TreeKind : uint8_t { Oak, Birch, Spruce, Jungle, Acacia };

// A generated tree standing on a column: trunk from layer baseK (the first layer above the ground) up.
struct Tree {
    TreeKind kind;
    int baseK;
    int trunk;  // trunk height in blocks
};
inline constexpr int kTreeRadius = 2;      // columns the canopy reaches from the trunk
inline constexpr int kTreeMaxHeight = 11;  // layers above baseK any tree can reach

// The generated plants of one column: blocks[0 .. count) stacked upwards from layer k0 (in the air above the
// ground, or in the sea above the seabed). Cacti count as plants here (they are generated the same way) though
// they are solid blocks.
inline constexpr int kMaxPlantStack = 16;
inline constexpr int kMaxLandPlant = 3;  // layers a plant on land can reach above the ground (cacti)
struct PlantStack {
    int k0 = 0;
    int count = 0;
    std::array<Block, kMaxPlantStack> blocks{};
};

class Caves;
class WorldMap;
class Rivers;

enum class Biome : uint8_t {
    Ocean, DeepOcean, FrozenOcean, River, Beach, StonyShore,
    IceCap, Tundra, Alpine, Mountain, Taiga,
    Forest, BirchForest, Plains, Steppe, Swamp,
    Jungle, Savanna, Desert, Badlands,
    Count
};
const char* biomeName(Biome b);

// What a column is made of, apart from its caves, trees, plants and rock types.
struct ColumnInfo {
    int h = 0;                      // surface height: layers below are solid
    int water = planet::kSeaLevel;  // water fills layers [h, water) (the sea, a river or a lake)
    Biome biome = Biome::Plains;
    Block top = Block::Grass;       // the top solid layer (h - 1)
    Block soil = Block::Dirt;       // the soil layers under it (badlands: banded terracotta instead)
    bool ice = false;               // the top water layer is frozen
    float celsius = 15.0f;          // annual mean temperature at the surface
};

// Per-column parameters of the rock strata (see Terrain::stoneAt): cheap to evaluate for every layer.
struct Strata {
    int offset;        // layers the sedimentary and deep bands are shifted by (warps and tilts them)
    int province;      // 0..3: which sedimentary rocks dominate
    int metaDepth;     // depth below the surface where metamorphic rock starts
    int igneousDepth;  // and where deep igneous rock starts
    bool sandy;        // the column is capped by sand: sandstone under it
    bool badlands;     // banded terracotta down to some depth
};

// Procedural planet: continents and oceans (about 70% sea), mountain belts and an Earth-like climate (from
// latitude, the winds and the sea) deciding each column's biome, rivers and lakes from a drainage network, and
// caves carved into it all; plus a sparse store of player edits. The generator is pure and safe to call from
// any thread; edits are guarded by a shared mutex.
class Terrain {
public:
    explicit Terrain(uint32_t seed);
    ~Terrain();

    // Surface height in layers relative to sea level at a planet direction: layers below are solid.
    double height(const glm::dvec3& dir) const;
    int columnHeight(int face, int i, int j) const;  // floor(height) at the column's centre
    // The column at a planet direction, worked out from scratch (height, water, biome, ground).
    ColumnInfo column(const glm::dvec3& dir) const;
    // The same for a wrapped column, cached in the cave tiles.
    ColumnInfo columnInfo(const planet::Column& c) const;

    // Climate at a planet direction for ground at height h.
    struct Climate {
        double temperature, humidity;  // both [0, 1] (for colours)
        double celsius;                // annual mean temperature at that height
        double swamp;                  // 0..1, how swampy the lowland is
    };
    Climate climate(const glm::dvec3& dir, double h) const;
    // Biome grass colour (sRGB) at a planet direction for ground at height h, from the climate: warm and wet is
    // lush green, warm and dry is yellowed, cold is a bluish green, swamps are olive.
    glm::u8vec3 grassTint(const glm::dvec3& dir, double h) const;

    // Trees. Faces are split into kTreeGrid x kTreeGrid column cells, each holding at most one tree at a
    // hashed column (offsets 0-2, so trunks stand at least 3 apart). treeAt is cheap for columns without one:
    // a hash and, rarely, a column evaluation; only actual trees do the rest.
    static constexpr int kTreeGrid = 5;
    std::optional<Tree> treeAt(const planet::Column& c) const;
    // The tree candidate of a grid cell (face-local, unwrapped): its column and tree, if any.
    // checkCaves: skip trees whose ground was carved away (coarse LOD levels pass false: they draw no caves).
    std::optional<std::pair<planet::Column, Tree>> treeInCell(int face, int gx, int gy, bool checkCaves = true) const;
    // Block of a tree at an offset from its trunk base (dk = layer - baseK), or Air. Symmetric under 90 degree
    // rotations and mirroring of (dx, dy), so trees read the same from either side of a face edge.
    static Block treeBlock(const Tree& t, int dx, int dy, int dk);
    // Generated plants of a column (they still give way to trees: see blockAt). Cheap: a hash and a few
    // single-octave noise lookups.
    PlantStack plants(const planet::Column& c, const ColumnInfo& info) const;
    // Horizontal offset (in blocks, each axis within +-0.2) of the plant drawn in a column, so rows of plants
    // do not line up with the grid.
    glm::vec2 plantOffset(const planet::Column& c) const;

    // Expected fraction of the ground under canopy at a planet direction in a biome (for the far-away colour),
    // and the leaves of that canopy.
    double forestCover(const glm::dvec3& dir, Biome biome) const;
    static Block canopyLeaves(Biome biome);

    // Generated (unedited) block at layer k of a column, before caves, trees, plants and strata: deep rock is
    // Stone (see stoneAt for its actual type).
    static Block generatedBlock(const ColumnInfo& c, int k);
    // Layers of soil (the surface block and dirt or sand) above the rock.
    static constexpr int kSoilDepth = 4;
    // The terracotta of the badlands' colour bands at layer k.
    static Block terracottaBand(int k);
    Strata strata(const planet::Column& c, const ColumnInfo& info) const;
    // The rock type at layer k (below the soil) of a column with height h and strata s.
    Block stoneAt(const Strata& s, int h, int k) const;
    // Caves, ravines, ores and rock blobs (nullptr never: disabled caves just generate nothing).
    const Caves& caves() const { return *caves_; }
    const WorldMap& worldMap() const { return *map_; }
    const Rivers& rivers() const { return *rivers_; }
    // Whether the top layer of a column (h - 1) was carved away: nothing grows there.
    bool groundCarved(const planet::Column& c, int h) const;

    // Final block including edits; (i, j) may lie past a face edge.
    Block blockAt(int face, int i, int j, int k) const;
    // The same for an already wrapped column whose columnHeight is h.
    Block blockAt(const planet::Column& c, int h, int k) const;
    int columnHeight(const planet::Column& c) const { return columnHeight(c.face, c.i, c.j); }

    void setBlock(int face, int i, int j, int k, Block b);

    using ColumnEdits = std::vector<std::pair<int, Block>>;  // (layer, block)
    // Edits for a column (already wrapped), or nullptr. Caller must hold editLock() shared.
    const ColumnEdits* editsFor(const planet::Column& c) const;
    std::shared_mutex& editLock() const { return editMutex_; }

    // Every placed torch, as (face, i, j, k) with the column already wrapped. Light sources for the renderer.
    using TorchCell = std::array<int, 4>;
    std::vector<TorchCell> torches() const;

    // Saving and loading: every edit, as (columnKey, edits). importEdits replaces the store (and the torches) and
    // must run before anything has been meshed from it.
    std::vector<std::pair<uint64_t, ColumnEdits>> exportEdits() const;
    void importEdits(std::vector<std::pair<uint64_t, ColumnEdits>> edits);

    double noise(const glm::dvec3& p) const;  // 3D gradient noise, roughly [-1, 1]
    double fbm(glm::dvec3 p, int octaves) const;
    double ridged(glm::dvec3 p, int octaves) const;  // ridged multifractal, [0, 1]
    // Climate sampling point: the direction warped a little, so biome borders wander (baked into WorldMap).
    glm::dvec3 climateDir(const glm::dvec3& dir) const;
    // Raw large-scale shape noise (see WorldMap).
    double beltNoise(const glm::dvec3& p) const;
    double plateauNoise(const glm::dvec3& p) const;

    // Everything the height function works out on the way, for picking the biome.
    struct Shape {
        double h;                    // final height
        double continent, belt;      // continent value (0 at the coast) and mountain belt strength 0..1
        double temp0, precip, mesa;  // sea-level climate (warped) and the badlands noise
        double desert, badlands, swamp;  // shaping weights 0..1
        int water;                   // water surface layer (sea level, or a river or lake)
        bool river;                  // in a river channel or lake
    };
    Shape shape(const glm::dvec3& dir) const;
    // The biome and ground of a column from its shape.
    ColumnInfo pickColumn(const glm::dvec3& dir, const Shape& s) const;

private:
    // Tree probability per grid cell.
    double forestDensity(const glm::dvec3& dir, Biome biome) const;
    // Block of the generated trees around a column at layer k (Air if none).
    Block treeBlockAt(const planet::Column& c, int k) const;
    // treeInCell without the per-thread result cache.
    std::optional<std::pair<planet::Column, Tree>> computeTreeInCell(int face, int gx, int gy, bool checkCaves) const;

    uint64_t instance_ = 0;  // tells this instance's thread-local tree cache entries apart

    uint32_t seed_ = 0;
    bool trees_ = true;   // debug: WORLDTHING_NO_TREES turns tree generation off (for A/B benchmarks)
    bool plants_ = true;  // debug: WORLDTHING_NO_PLANTS turns plant generation off

    std::array<uint8_t, 512> perm_{};
    std::unique_ptr<WorldMap> map_;
    std::unique_ptr<Rivers> rivers_;
    std::unique_ptr<Caves> caves_;

    mutable std::shared_mutex editMutex_;
    std::unordered_map<uint64_t, ColumnEdits> edits_;
    std::set<TorchCell> torches_;
};
