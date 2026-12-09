#pragma once

#include "Terrain.h"

#include <glm/glm.hpp>

#include <array>
#include <vector>

// Block textures: one 64x64 layer each in a texture array, loaded from textures/blocks64/<name>.png (made by
// tools/gen_textures_64.py from the 16x16 originals in textures/blocks/).
// The alpha channel the renderer builds is a tint mask: where it is 1, the texture is multiplied by the
// vertex colour (the biome tint), like Minecraft's grass colormap.
enum class BlockTex : int8_t {
    None = -1, Stone, Dirt, GrassTop, GrassSide, Sand, Snow, Torch,
    OakLog, OakLogTop, BirchLog, BirchLogTop, SpruceLog, SpruceLogTop, OakLeaves, BirchLeaves, SpruceLeaves,
    // In the same order as the blocks Lava .. TinOre.
    Lava, Sandstone, Limestone, Shale, Conglomerate, Slate, Marble, Granite, Diorite, Basalt, Gabbro,
    CoalOre, IronOre, CopperOre, TinOre,
    ShortGrass, Fern, TallGrassBottom, TallGrassTop, RedFlower, YellowFlower, BlueFlower, WhiteFlower, PurpleFlower,
    SunflowerBottom, SunflowerTop, DeadBush, Seagrass, Kelp, KelpTop, DryGrass, Bush, ReedsBottom, ReedsTop,
    // Biome ground, cactus and the tropical trees.
    RedSand, Gravel, Mud, Clay, PodzolTop, PodzolSide, CoarseDirt, SnowyGrassSide, Ice, PackedIce,
    Terracotta, TerracottaOrange, TerracottaRed, TerracottaYellow, TerracottaWhite, TerracottaBrown,
    CactusSide, CactusTop, JungleLog, JungleLogTop, JungleLeaves, AcaciaLog, AcaciaLogTop, AcaciaLeaves,
    Planks,
    Water,  // the inventory icon only: water itself is drawn by the water shader
    Count
};

struct BlockTexFile {
    const char* name;
    // Green: only the green pixels (grass side overhang). Emissive: not a tint; the mask marks the glowing
    // pixels (the torch flame), which the shaders light by themselves. Cutout: alpha is the PNG's coverage
    // instead of a mask (plants); the vertex colour multiplies the whole texture (white unless tinted), and
    // mipmaps keep the coverage so plants do not thin out with distance.
    enum class Tint { None, All, Green, Emissive, Cutout } tint;
};

inline constexpr BlockTexFile kBlockTexFiles[] = {
    {"stone", BlockTexFile::Tint::None},
    {"dirt", BlockTexFile::Tint::None},
    {"grass_block_top", BlockTexFile::Tint::All},
    {"grass_block_side", BlockTexFile::Tint::Green},
    {"sand", BlockTexFile::Tint::None},
    {"powder_snow", BlockTexFile::Tint::None},
    {"torch", BlockTexFile::Tint::Emissive},
    {"oak_log", BlockTexFile::Tint::None},
    {"oak_log_top", BlockTexFile::Tint::None},
    {"birch_log", BlockTexFile::Tint::None},
    {"birch_log_top", BlockTexFile::Tint::None},
    {"spruce_log", BlockTexFile::Tint::None},
    {"spruce_log_top", BlockTexFile::Tint::None},
    {"oak_leaves", BlockTexFile::Tint::Cutout},
    {"birch_leaves", BlockTexFile::Tint::Cutout},
    {"spruce_leaves", BlockTexFile::Tint::Cutout},
    {"lava", BlockTexFile::Tint::None},  // self-lit as a whole (see kVertexLava), not through a mask
    {"sandstone", BlockTexFile::Tint::None},
    {"limestone", BlockTexFile::Tint::None},
    {"shale", BlockTexFile::Tint::None},
    {"conglomerate", BlockTexFile::Tint::None},
    {"slate", BlockTexFile::Tint::None},
    {"marble", BlockTexFile::Tint::None},
    {"granite", BlockTexFile::Tint::None},
    {"diorite", BlockTexFile::Tint::None},
    {"basalt", BlockTexFile::Tint::None},
    {"gabbro", BlockTexFile::Tint::None},
    {"coal_ore", BlockTexFile::Tint::None},
    {"iron_ore", BlockTexFile::Tint::None},
    {"copper_ore", BlockTexFile::Tint::None},
    {"tin_ore", BlockTexFile::Tint::None},
    {"short_grass", BlockTexFile::Tint::Cutout},
    {"fern", BlockTexFile::Tint::Cutout},
    {"tall_grass_bottom", BlockTexFile::Tint::Cutout},
    {"tall_grass_top", BlockTexFile::Tint::Cutout},
    {"red_flower", BlockTexFile::Tint::Cutout},
    {"yellow_flower", BlockTexFile::Tint::Cutout},
    {"blue_flower", BlockTexFile::Tint::Cutout},
    {"white_flower", BlockTexFile::Tint::Cutout},
    {"purple_flower", BlockTexFile::Tint::Cutout},
    {"sunflower_bottom", BlockTexFile::Tint::Cutout},
    {"sunflower_top", BlockTexFile::Tint::Cutout},
    {"dead_bush", BlockTexFile::Tint::Cutout},
    {"seagrass", BlockTexFile::Tint::Cutout},
    {"kelp", BlockTexFile::Tint::Cutout},
    {"kelp_top", BlockTexFile::Tint::Cutout},
    {"dry_grass", BlockTexFile::Tint::Cutout},
    {"bush", BlockTexFile::Tint::Cutout},
    {"reeds_bottom", BlockTexFile::Tint::Cutout},
    {"reeds_top", BlockTexFile::Tint::Cutout},
    {"red_sand", BlockTexFile::Tint::None},
    {"gravel", BlockTexFile::Tint::None},
    {"mud", BlockTexFile::Tint::None},
    {"clay", BlockTexFile::Tint::None},
    {"podzol_top", BlockTexFile::Tint::None},
    {"podzol_side", BlockTexFile::Tint::None},
    {"coarse_dirt", BlockTexFile::Tint::None},
    {"snowy_grass_side", BlockTexFile::Tint::None},
    {"ice", BlockTexFile::Tint::None},
    {"packed_ice", BlockTexFile::Tint::None},
    {"terracotta", BlockTexFile::Tint::None},
    {"terracotta_orange", BlockTexFile::Tint::None},
    {"terracotta_red", BlockTexFile::Tint::None},
    {"terracotta_yellow", BlockTexFile::Tint::None},
    {"terracotta_white", BlockTexFile::Tint::None},
    {"terracotta_brown", BlockTexFile::Tint::None},
    {"cactus_side", BlockTexFile::Tint::None},
    {"cactus_top", BlockTexFile::Tint::None},
    {"jungle_log", BlockTexFile::Tint::None},
    {"jungle_log_top", BlockTexFile::Tint::None},
    {"jungle_leaves", BlockTexFile::Tint::Cutout},
    {"acacia_log", BlockTexFile::Tint::None},
    {"acacia_log_top", BlockTexFile::Tint::None},
    {"acacia_leaves", BlockTexFile::Tint::Cutout},
    {"planks", BlockTexFile::Tint::None},
    {"water", BlockTexFile::Tint::None},
};
static_assert(std::size(kBlockTexFiles) == static_cast<size_t>(BlockTex::Count));

// Textures with see-through gaps (alpha is coverage, alpha-tested in the shaders): plants and leaves.
inline bool isCutoutTexture(BlockTex t) {
    return t != BlockTex::None && kBlockTexFiles[static_cast<int>(t)].tint == BlockTexFile::Tint::Cutout;
}

// Texture of a block face. dir: 0..3 = sides, 4 = top, 5 = bottom. None: drawn in blockColor.
inline BlockTex blockTexture(Block b, int dir) {
    switch (b) {
        case Block::Stone: return BlockTex::Stone;
        case Block::Dirt: return BlockTex::Dirt;
        case Block::Grass: return dir == 4 ? BlockTex::GrassTop : dir == 5 ? BlockTex::Dirt : BlockTex::GrassSide;
        case Block::Sand: return BlockTex::Sand;
        case Block::Planks: return BlockTex::Planks;
        case Block::Snow: return BlockTex::Snow;
        case Block::Torch: return BlockTex::Torch;
        case Block::OakLog: return dir >= 4 ? BlockTex::OakLogTop : BlockTex::OakLog;
        case Block::BirchLog: return dir >= 4 ? BlockTex::BirchLogTop : BlockTex::BirchLog;
        case Block::SpruceLog: return dir >= 4 ? BlockTex::SpruceLogTop : BlockTex::SpruceLog;
        case Block::OakLeaves: return BlockTex::OakLeaves;
        case Block::BirchLeaves: return BlockTex::BirchLeaves;
        case Block::SpruceLeaves: return BlockTex::SpruceLeaves;
        case Block::RedSand: return BlockTex::RedSand;
        case Block::Gravel: return BlockTex::Gravel;
        case Block::Mud: return BlockTex::Mud;
        case Block::Clay: return BlockTex::Clay;
        case Block::Podzol: return dir == 4 ? BlockTex::PodzolTop : dir == 5 ? BlockTex::Dirt : BlockTex::PodzolSide;
        case Block::CoarseDirt: return BlockTex::CoarseDirt;
        case Block::SnowyGrass: return dir == 4 ? BlockTex::Snow : dir == 5 ? BlockTex::Dirt : BlockTex::SnowyGrassSide;
        case Block::Ice: return BlockTex::Ice;
        case Block::PackedIce: return BlockTex::PackedIce;
        case Block::Cactus: return dir >= 4 ? BlockTex::CactusTop : BlockTex::CactusSide;
        case Block::JungleLog: return dir >= 4 ? BlockTex::JungleLogTop : BlockTex::JungleLog;
        case Block::AcaciaLog: return dir >= 4 ? BlockTex::AcaciaLogTop : BlockTex::AcaciaLog;
        case Block::JungleLeaves: return BlockTex::JungleLeaves;
        case Block::AcaciaLeaves: return BlockTex::AcaciaLeaves;
        default: break;
    }
    if (b >= Block::Lava && b <= Block::TinOre)  // in the same order too
        return static_cast<BlockTex>(static_cast<int>(BlockTex::Lava) + (static_cast<int>(b) - static_cast<int>(Block::Lava)));
    if (isTerracotta(b))
        return static_cast<BlockTex>(static_cast<int>(BlockTex::Terracotta) +
                                     (static_cast<int>(b) - static_cast<int>(Block::Terracotta)));
    if (isPlant(b))  // plant blocks and their textures are in the same order
        return static_cast<BlockTex>(static_cast<int>(BlockTex::ShortGrass) +
                                     (static_cast<int>(b) - static_cast<int>(Block::ShortGrass)));
    return BlockTex::None;
}
static_assert(static_cast<int>(BlockTex::TinOre) - static_cast<int>(BlockTex::Lava) ==
              static_cast<int>(Block::TinOre) - static_cast<int>(Block::Lava));
static_assert(static_cast<int>(BlockTex::ReedsTop) - static_cast<int>(BlockTex::ShortGrass) ==
              static_cast<int>(Block::ReedsUpper) - static_cast<int>(Block::ShortGrass));
static_assert(static_cast<int>(BlockTex::TerracottaBrown) - static_cast<int>(BlockTex::Terracotta) ==
              static_cast<int>(Block::TerracottaBrown) - static_cast<int>(Block::Terracotta));

// Grey plants coloured by the biome like the grass.
inline bool isGrassyPlant(Block b) { return (b >= Block::ShortGrass && b <= Block::TallGrassUpper) || b == Block::Bush; }
// Blocks whose textures carry a tint mask (or are cut-out grey plants), so their vertices carry a tint.
inline bool blockTinted(Block b) { return b == Block::Grass || isTreeLeaves(b) || isGrassyPlant(b); }
// Whether the tint follows the biome (the grass colour) rather than being fixed.
inline bool blockTintFollowsBiome(Block b) {
    return b == Block::Grass || b == Block::OakLeaves || b == Block::JungleLeaves || isGrassyPlant(b);
}
// The tint (sRGB) of a tinted block, given the biome's grass colour.
inline glm::u8vec3 blockTint(Block b, glm::u8vec3 grass) {
    switch (b) {
        case Block::JungleLeaves:  // lusher and deeper still
            return {static_cast<uint8_t>(grass.r * 0.62f), static_cast<uint8_t>(grass.g * 0.86f),
                    static_cast<uint8_t>(grass.b * 0.5f)};
        case Block::AcaciaLeaves: return {150, 160, 72};
        case Block::OakLeaves:  // the biome colour, deeper: foliage is darker than the grass under it
            return {static_cast<uint8_t>(grass.r * 0.72f), static_cast<uint8_t>(grass.g * 0.82f),
                    static_cast<uint8_t>(grass.b * 0.66f)};
        case Block::BirchLeaves: return {136, 170, 88};
        case Block::SpruceLeaves: return {92, 136, 102};
        default: return grass;
    }
}

// Texture of a block's inventory icon face (as blockTexture, plus water, which has no world texture).
inline BlockTex iconTexture(Block b, int dir) { return b == Block::Water ? BlockTex::Water : blockTexture(b, dir); }

inline constexpr int kBlockTexSize = 64;
inline constexpr uint32_t kBlockTexMips = 7;  // 64 .. 1

// The torch model: a stick 2/16 of a block square and 10/16 tall standing in the middle of its cell, textured
// from the matching part of torch.png. Its sizes are in sixteenths of a block (model texels), independent of the
// texture resolution: columns 7-8, flame in rows 6-7, wood down to row 15 (x4 in the 64x64 texture). The shaders
// (terrain.glsl, terrain.vert, mesh.vert) hard-code the same numbers.
inline constexpr int kTorchModelGrid = 16;
inline constexpr int kTorchTexelX = 7;  // first model-texel column of the stick
inline constexpr int kTorchTexelTop = 6;  // texel row of the stick's top (the flame)
inline constexpr int kTorchTexelWidth = 2;
inline constexpr int kTorchTexelHeight = 10;
using BlockTexTexels = std::array<glm::vec4, kBlockTexSize * kBlockTexSize>;  // linear rgb, a = tint mask

// Loads every layer of kBlockTexFiles (throws on a missing or mis-sized file). Grass side textures come
// pre-coloured: their green pixels are turned back into grey (relative to Minecraft's default grass colour)
// and masked, so the overhang follows the biome too.
std::vector<BlockTexTexels> loadBlockTextureTexels();

// Each layer's average texel (linear rgb, a = masked fraction), loaded once on first use. Thread-safe.
const std::vector<glm::vec4>& blockTextureMeans();
