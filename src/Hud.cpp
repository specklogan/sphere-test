#include "Hud.h"

#include "BlockTextures.h"

#include <algorithm>
#include <cmath>

namespace {

using Color = UiBuilder::Color;
const Color kWhite{255, 255, 255, 255};

// Minecraft's default grass colour: the icon's grass is not tied to a biome.
const glm::u8vec3 kIconGrassTint{145, 189, 89};

// The HUD's pixel font (original): printable ASCII from ' ', each glyph as rows separated by spaces ('#' lit),
// 1-5 columns wide. Rows 0-6 sit on the baseline (row 6); an eighth row is a descender.
constexpr const char* kFont[95] = {
    "... ... ... ... ... ... ...",                              // ' '
    "# # # # # . #",                                            // !
    "#.# #.# ... ... ... ... ...",                              // "
    ".#.#. .#.#. ##### .#.#. ##### .#.#. .#.#.",                // #
    "..#.. .#### #.... .###. ....# ####. ..#..",                // $
    "#...# #..#. ...#. ..#.. .#... .#..# #...#",                // %
    "..#.. .#.#. ..#.. .##.# #..#. #..#. .##.#",                // &
    "# # . . . . .",                                            // '
    "..# .#. #.. #.. #.. .#. ..#",                              // (
    "#.. .#. ..# ..# ..# .#. #..",                              // )
    "..... #.#.# .###. #.#.# ..... ..... .....",                // *
    "..... ..#.. ..#.. ##### ..#.. ..#.. .....",                // +
    ". . . . . # # #",                                          // ,
    "..... ..... ..... ##### ..... ..... .....",                // -
    ". . . . . . #",                                            // .
    "....# ...#. ...#. ..#.. .#... .#... #....",                // /
    ".###. #...# #..## #.#.# ##..# #...# .###.",                // 0
    "..#.. .##.. ..#.. ..#.. ..#.. ..#.. #####",                // 1
    ".###. #...# ....# ..##. .#... #.... #####",                // 2
    ".###. #...# ....# ..##. ....# #...# .###.",                // 3
    "...## ..#.# .#..# #...# ##### ....# ....#",                // 4
    "##### #.... ####. ....# ....# #...# .###.",                // 5
    "..##. .#... #.... ####. #...# #...# .###.",                // 6
    "##### #...# ....# ...#. ..#.. ..#.. ..#..",                // 7
    ".###. #...# #...# .###. #...# #...# .###.",                // 8
    ".###. #...# #...# .#### ....# ...#. .##..",                // 9
    ". # # . . # #",                                            // :
    ". # # . . # # #",                                          // ;
    "...# ..#. .#.. #... .#.. ..#. ...#",                       // <
    "..... ..... ##### ..... ..... ##### .....",                // =
    "#... .#.. ..#. ...# ..#. .#.. #...",                       // >
    ".###. #...# ....# ...#. ..#.. ..... ..#..",                // ?
    ".###. #...# #.### #.#.# #.### #.... .###.",                // @
    ".###. #...# #...# ##### #...# #...# #...#",                // A
    "####. #...# ####. #...# #...# #...# ####.",                // B
    ".###. #...# #.... #.... #.... #...# .###.",                // C
    "####. #...# #...# #...# #...# #...# ####.",                // D
    "##### #.... ####. #.... #.... #.... #####",                // E
    "##### #.... ####. #.... #.... #.... #....",                // F
    ".#### #.... #..## #...# #...# #...# .###.",                // G
    "#...# #...# ##### #...# #...# #...# #...#",                // H
    "### .#. .#. .#. .#. .#. ###",                              // I
    "....# ....# ....# ....# ....# #...# .###.",                // J
    "#...# #..#. ###.. #..#. #...# #...# #...#",                // K
    "#.... #.... #.... #.... #.... #.... #####",                // L
    "#...# ##.## #.#.# #...# #...# #...# #...#",                // M
    "#...# ##..# #.#.# #..## #...# #...# #...#",                // N
    ".###. #...# #...# #...# #...# #...# .###.",                // O
    "####. #...# ####. #.... #.... #.... #....",                // P
    ".###. #...# #...# #...# #...# #..#. .##.#",                // Q
    "####. #...# ####. #...# #...# #...# #...#",                // R
    ".#### #.... .###. ....# ....# #...# .###.",                // S
    "##### ..#.. ..#.. ..#.. ..#.. ..#.. ..#..",                // T
    "#...# #...# #...# #...# #...# #...# .###.",                // U
    "#...# #...# #...# #...# .#.#. .#.#. ..#..",                // V
    "#...# #...# #...# #...# #.#.# ##.## #...#",                // W
    "#...# .#.#. ..#.. .#.#. #...# #...# #...#",                // X
    "#...# .#.#. ..#.. ..#.. ..#.. ..#.. ..#..",                // Y
    "##### ....# ...#. ..#.. .#... #.... #####",                // Z
    "### #.. #.. #.. #.. #.. ###",                              // [
    "#.... .#... .#... ..#.. ...#. ...#. ....#",                // backslash
    "### ..# ..# ..# ..# ..# ###",                              // ]
    "..#.. .#.#. #...# ..... ..... ..... .....",                // ^
    "..... ..... ..... ..... ..... ..... ..... #####",          // _
    "#. .# .. .. .. .. ..",                                     // `
    "..... ..... .###. ....# .#### #...# .####",                // a
    "#.... #.... #.##. ##..# #...# #...# ####.",                // b
    "..... ..... .###. #...# #.... #...# .###.",                // c
    "....# ....# .##.# #..## #...# #...# .####",                // d
    "..... ..... .###. #...# ##### #.... .####",                // e
    "..## .#.. #### .#.. .#.. .#.. .#..",                       // f
    "..... ..... .#### #...# #...# .#### ....# ####.",          // g
    "#.... #.... #.##. ##..# #...# #...# #...#",                // h
    "# . # # # # #",                                            // i
    "...# .... ...# ...# ...# ...# #..# .##.",                  // j
    "#... #... #..# #.#. ##.. #.#. #..#",                       // k
    "#. #. #. #. #. #. .#",                                     // l
    "..... ..... ##.#. #.#.# #.#.# #...# #...#",                // m
    "..... ..... ####. #...# #...# #...# #...#",                // n
    "..... ..... .###. #...# #...# #...# .###.",                // o
    "..... ..... #.##. ##..# #...# ####. #.... #....",          // p
    "..... ..... .##.# #..## #...# .#### ....# ....#",          // q
    "..... ..... #.##. ##..# #.... #.... #....",                // r
    "..... ..... .#### #.... .###. ....# ####.",                // s
    ".#.. .#.. #### .#.. .#.. .#.. ..##",                       // t
    "..... ..... #...# #...# #...# #...# .####",                // u
    "..... ..... #...# #...# #...# .#.#. ..#..",                // v
    "..... ..... #...# #...# #.#.# #.#.# .####",                // w
    "..... ..... #...# .#.#. ..#.. .#.#. #...#",                // x
    "..... ..... #...# #...# #...# .#### ....# ####.",          // y
    "..... ..... ##### ...#. ..#.. .#... #####",                // z
    "..# .#. .#. #.. .#. .#. ..#",                              // {
    "# # # # # # #",                                            // |
    "#.. .#. .#. ..# .#. .#. #..",                              // }
    "..... ..... .##.# #..#. ..... ..... .....",                // ~
};

const char* glyphFor(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u >= 32 && u < 127 ? kFont[u - 32] : kFont['?' - 32];
}

int glyphWidth(const char* g) {
    int w = 0;
    while (g[w] && g[w] != ' ') ++w;
    return w;
}

Color iconTint(Block block) {
    if (!blockTinted(block)) return kWhite;
    const glm::u8vec3 t = blockTint(block, kIconGrassTint);
    return {t.r, t.g, t.b, 255};
}

}  // namespace

namespace {
int gGuiScalePreference = 0;
}

int maxGuiScale(uint32_t width, uint32_t height) {
    int scale = 1;
    while (width / (scale + 1) >= 320 && height / (scale + 1) >= 240) ++scale;
    return scale;
}

int guiScale(uint32_t width, uint32_t height) {
    const int most = maxGuiScale(width, height);
    return gGuiScalePreference > 0 ? std::min(gGuiScalePreference, most) : most;
}

void setGuiScalePreference(int scale) { gGuiScalePreference = std::max(0, scale); }
int guiScalePreference() { return gGuiScalePreference; }

void UiBuilder::quad(const glm::vec2 (&p)[4], const glm::vec2 (&uv)[4], Color color, Color tint, int layer) {
    for (int i : {0, 1, 2, 0, 2, 3}) out_.push_back({p[i], uv[i], color, tint, layer, 0.0f});
}

void UiBuilder::rect(float x, float y, float w, float h, Color color) {
    const glm::vec2 p[4] = {at(x, y), at(x + w, y), at(x + w, y + h), at(x, y + h)};
    const glm::vec2 uv[4] = {};
    quad(p, uv, color);
}

void UiBuilder::frame(float x, float y, float w, float h, float t, Color color) {
    rect(x, y, w, t, color);
    rect(x, y + h - t, w, t, color);
    rect(x, y + t, t, h - 2 * t, color);
    rect(x + w - t, y + t, t, h - 2 * t, color);
}

void UiBuilder::slot(float x, float y) {
    rect(x, y, 17, 1, {55, 55, 55, 255});          // shadowed top edge
    rect(x, y + 1, 1, 16, {55, 55, 55, 255});      // shadowed left edge
    rect(x + 1, y + 17, 17, 1, {255, 255, 255, 255});  // lit bottom edge
    rect(x + 17, y + 1, 1, 16, {255, 255, 255, 255});  // lit right edge
    rect(x + 17, y, 1, 1, {139, 139, 139, 255});
    rect(x, y + 17, 1, 1, {139, 139, 139, 255});
    rect(x + 1, y + 1, 16, 16, {139, 139, 139, 255});  // recess
}

void UiBuilder::panel(float x, float y, float w, float h) {
    rect(x + 1, y, w - 2, 1, {0, 0, 0, 255});
    rect(x + 1, y + h - 1, w - 2, 1, {0, 0, 0, 255});
    rect(x, y + 1, 1, h - 2, {0, 0, 0, 255});
    rect(x + w - 1, y + 1, 1, h - 2, {0, 0, 0, 255});
    rect(x + 1, y + 1, w - 2, h - 2, {198, 198, 198, 255});
    rect(x + 1, y + 1, w - 3, 2, {255, 255, 255, 255});   // lit top
    rect(x + 1, y + 3, 2, h - 5, {255, 255, 255, 255});   // lit left
    rect(x + 3, y + h - 3, w - 4, 2, {85, 85, 85, 255});  // shadowed bottom
    rect(x + w - 3, y + 2, 2, h - 5, {85, 85, 85, 255});  // shadowed right
}

void UiBuilder::blockTile(float x, float y, float size, Block block, Color color) {
    const glm::vec2 p[4] = {at(x, y), at(x + size, y), at(x + size, y + size), at(x, y + size)};
    const glm::vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    quad(p, uv, color, iconTint(block), static_cast<int>(iconTexture(block, 4)));
}

void UiBuilder::itemIcon(float x, float y, Block block) {
    if (block == Block::Air) return;
    if (block == Block::Torch) torchIcon(x, y);
    else if (isPlant(block)) plantIcon(x, y, block);
    else blockIcon(x, y, block);
}

// A block as a small isometric cube filling the 16 x 16 icon box at (x, y): top lit, the two visible sides
// shaded, like an inventory icon.
void UiBuilder::blockIcon(float x, float y, Block block) {
    const float w = 7.0f;          // half width
    const float rh = w * 0.5f;     // half height of the top face
    const float side = w * 1.15f;  // height of the side faces
    const float cx = x + 8.0f;
    const float top = y + 8.0f - (2.0f * rh + side) * 0.5f;
    const glm::vec2 T = at(cx, top), R = at(cx + w, top + rh), B = at(cx, top + 2 * rh), L = at(cx - w, top + rh);
    const glm::vec2 down = glm::vec2(0.0f, side * scale_);

    const glm::vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    const Color tint = iconTint(block);
    auto face = [&](const glm::vec2 (&p)[4], int dir, uint8_t shade) {
        const BlockTex tex = iconTexture(block, dir);
        const glm::u8vec3 base = tex == BlockTex::None ? blockColor(block) : glm::u8vec3(255);
        const Color color{base.r * shade / 255, base.g * shade / 255, base.b * shade / 255, 255};
        quad(p, uv, color, tint, static_cast<int>(tex) | (isCutoutTexture(tex) ? kUiCutout : 0));
    };
    face({T, R, B, L}, 4, 255);
    face({L, B, B + down, L + down}, 0, 204);
    face({B, R, R + down, B + down}, 0, 153);
}

// A plant, as its flat cut-out texture. Two-block plants show their upper half (the flower, the cattail).
void UiBuilder::plantIcon(float x, float y, Block block) {
    if (isTallPlantLower(block)) block = static_cast<Block>(static_cast<int>(block) + 1);
    if (block == Block::Kelp) block = Block::KelpTop;
    const glm::vec2 p[4] = {at(x, y), at(x + 16, y), at(x + 16, y + 16), at(x, y + 16)};
    const glm::vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    quad(p, uv, kWhite, iconTint(block), static_cast<int>(blockTexture(block, 0)) | kUiCutout);
}

// The torch's stick, as its inventory sprite: the part of torch.png the 3D model uses, one model texel per
// GUI pixel.
void UiBuilder::torchIcon(float x, float y) {
    constexpr float t = 1.0f / kTorchModelGrid;
    const float x0 = x + kTorchTexelX, y0 = y + kTorchTexelTop;
    const glm::vec2 p[4] = {at(x0, y0), at(x0 + kTorchTexelWidth, y0),
                            at(x0 + kTorchTexelWidth, y0 + kTorchTexelHeight), at(x0, y0 + kTorchTexelHeight)};
    const float u0 = kTorchTexelX * t, u1 = (kTorchTexelX + kTorchTexelWidth) * t;
    const float v0 = kTorchTexelTop * t, v1 = (kTorchTexelTop + kTorchTexelHeight) * t;
    const glm::vec2 uv[4] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
    quad(p, uv, kWhite, kWhite, static_cast<int>(BlockTex::Torch));
}

float UiBuilder::glyphs(float x, float y, std::string_view s, Color color) {
    float pen = x;
    for (char c : s) {
        const char* g = glyphFor(c);
        const int w = glyphWidth(g);
        int row = 0;
        for (const char* r = g; *r; ++row) {
            // Each run of lit texels in the row becomes one rectangle.
            for (int col = 0; col < w;) {
                if (r[col] != '#') { ++col; continue; }
                int end = col;
                while (end < w && r[end] == '#') ++end;
                rect(pen + col, y + row, static_cast<float>(end - col), 1, color);
                col = end;
            }
            r += w;
            if (*r == ' ') ++r;
        }
        pen += w + 1;
    }
    return pen - x;
}

float UiBuilder::text(float x, float y, std::string_view s, Color color, bool shadow) {
    if (shadow) glyphs(x + 1, y + 1, s, {static_cast<uint8_t>(color.r / 4), static_cast<uint8_t>(color.g / 4),
                                         static_cast<uint8_t>(color.b / 4), color.a});
    return glyphs(x, y, s, color);
}

float UiBuilder::textWidth(std::string_view s) {
    float w = 0.0f;
    for (char c : s) w += glyphWidth(glyphFor(c)) + 1;
    return s.empty() ? 0.0f : w - 1.0f;
}

void buildHotbar(const HotbarState& hotbar, uint32_t width, uint32_t height, std::vector<UiVertex>& out) {
    if (!hotbar.visible) return;
    constexpr float kBarW = 182.0f, kBarH = 22.0f, kPitch = 20.0f;
    const int scale = guiScale(width, height);
    const glm::vec2 origin(std::floor((static_cast<float>(width) - kBarW * scale) * 0.5f),
                           static_cast<float>(height) - (kBarH + 1.0f) * scale);
    UiBuilder b(out, origin, static_cast<float>(scale));

    // The bar: a dark rim around a grey frame, each slot a dark recess with a bevelled edge.
    b.frame(0, 0, kBarW, kBarH, 1, {16, 16, 16, 220});
    b.frame(1, 1, kBarW - 2, kBarH - 2, 1, {139, 139, 139, 200});
    // Slots: 18 x 18 recesses 20 apart, so the grey between them is 2 wide.
    for (int i = 0; i < kHotbarSlots; ++i) {
        const float sx = 2 + kPitch * i, sy = 2;
        if (i + 1 < kHotbarSlots) b.rect(sx + 18, 2, 2, kBarH - 4, {139, 139, 139, 200});  // divider
        b.rect(sx, sy, 18, 1, {55, 55, 55, 210});   // shadowed top edge
        b.rect(sx, sy + 1, 1, 17, {55, 55, 55, 210});  // shadowed left edge
        b.rect(sx + 1, sy + 17, 17, 1, {198, 198, 198, 200});  // lit bottom edge
        b.rect(sx + 17, sy + 1, 1, 16, {198, 198, 198, 200});  // lit right edge
        b.rect(sx + 1, sy + 1, 16, 16, {48, 48, 48, 150});  // recess
    }

    // Items, 16 x 16 in the middle of their slot.
    for (int i = 0; i < kHotbarSlots; ++i) b.itemIcon(3 + kPitch * i, 3, hotbar.slots[i]);

    // Selection: a bright frame two GUI pixels thick, outlined, standing a pixel proud of the bar.
    const int sel = std::clamp(hotbar.selected, 0, kHotbarSlots - 1);
    const float x = -1 + kPitch * sel, y = -1;
    b.frame(x, y, 24, 24, 1, {0, 0, 0, 230});
    b.frame(x + 1, y + 1, 22, 22, 2, {235, 235, 235, 255});
    b.frame(x + 3, y + 3, 18, 18, 1, {0, 0, 0, 120});

    // The selected item's name above the bar.
    const Block held = hotbar.slots[sel];
    if (held != Block::Air && hotbar.nameTimer > 0.0f) {
        const char* name = blockDisplayName(held);
        const auto alpha = static_cast<uint8_t>(255.0f * std::min(hotbar.nameTimer / 0.5f, 1.0f));  // fades out
        b.text(std::floor((kBarW - UiBuilder::textWidth(name)) * 0.5f), -12, name, {255, 255, 255, alpha});
    }
}

const char* blockDisplayName(Block b) {
    switch (b) {
        case Block::Air: return "Air";
        case Block::Stone: return "Stone";
        case Block::Dirt: return "Dirt";
        case Block::Grass: return "Grass Block";
        case Block::Sand: return "Sand";
        case Block::Snow: return "Snow";
        case Block::Water: return "Water";
        case Block::Planks: return "Oak Planks";
        case Block::Torch: return "Torch";
        case Block::OakLog: return "Oak Log";
        case Block::OakLeaves: return "Oak Leaves";
        case Block::BirchLog: return "Birch Log";
        case Block::BirchLeaves: return "Birch Leaves";
        case Block::SpruceLog: return "Spruce Log";
        case Block::SpruceLeaves: return "Spruce Leaves";
        case Block::Lava: return "Lava";
        case Block::Sandstone: return "Sandstone";
        case Block::Limestone: return "Limestone";
        case Block::Shale: return "Shale";
        case Block::Conglomerate: return "Conglomerate";
        case Block::Slate: return "Slate";
        case Block::Marble: return "Marble";
        case Block::Granite: return "Granite";
        case Block::Diorite: return "Diorite";
        case Block::Basalt: return "Basalt";
        case Block::Gabbro: return "Gabbro";
        case Block::CoalOre: return "Coal Ore";
        case Block::IronOre: return "Iron Ore";
        case Block::CopperOre: return "Copper Ore";
        case Block::TinOre: return "Tin Ore";
        case Block::ShortGrass: return "Short Grass";
        case Block::Fern: return "Fern";
        case Block::TallGrassLower: case Block::TallGrassUpper: return "Tall Grass";
        case Block::RedFlower: return "Poppy";
        case Block::YellowFlower: return "Dandelion";
        case Block::BlueFlower: return "Cornflower";
        case Block::WhiteFlower: return "Daisy";
        case Block::PurpleFlower: return "Lavender";
        case Block::SunflowerLower: case Block::SunflowerUpper: return "Sunflower";
        case Block::DeadBush: return "Dead Bush";
        case Block::Seagrass: return "Seagrass";
        case Block::Kelp: case Block::KelpTop: return "Kelp";
        case Block::DryGrass: return "Dry Grass";
        case Block::Bush: return "Bush";
        case Block::ReedsLower: case Block::ReedsUpper: return "Reeds";
        case Block::RedSand: return "Red Sand";
        case Block::Gravel: return "Gravel";
        case Block::Mud: return "Mud";
        case Block::Clay: return "Clay";
        case Block::Podzol: return "Podzol";
        case Block::CoarseDirt: return "Coarse Dirt";
        case Block::SnowyGrass: return "Snowy Grass";
        case Block::Ice: return "Ice";
        case Block::PackedIce: return "Packed Ice";
        case Block::Terracotta: return "Terracotta";
        case Block::TerracottaOrange: return "Orange Terracotta";
        case Block::TerracottaRed: return "Red Terracotta";
        case Block::TerracottaYellow: return "Yellow Terracotta";
        case Block::TerracottaWhite: return "White Terracotta";
        case Block::TerracottaBrown: return "Brown Terracotta";
        case Block::Cactus: return "Cactus";
        case Block::JungleLog: return "Jungle Log";
        case Block::JungleLeaves: return "Jungle Leaves";
        case Block::AcaciaLog: return "Acacia Log";
        case Block::AcaciaLeaves: return "Acacia Leaves";
        case Block::Count: break;
    }
    return "?";
}
