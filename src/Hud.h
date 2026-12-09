#pragma once

#include "Terrain.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

// Screen-space HUD geometry, drawn over the tonemapped image by the UI pass (shaders/ui.vert, ui.frag).

inline constexpr int32_t kUiCutout = 0x100;  // UiVertex::layer flag: texture alpha is coverage

// 32-byte UI vertex. Positions are in framebuffer pixels, y down.
struct UiVertex {
    glm::vec2 pos;
    glm::vec2 uv;        // block texture coordinates (0..1 per texture), when layer >= 0
    glm::u8vec4 color;   // sRGB colour and alpha; multiplies the texture
    glm::u8vec4 tint;    // sRGB tint for the texture's tint-masked texels (grass), white otherwise
    int32_t layer = -1;  // block texture layer (| kUiCutout: alpha-tested sprite), or -1 for a flat colour
    float pad = 0.0f;
};
static_assert(sizeof(UiVertex) == 32);

inline constexpr int kHotbarSlots = 9;

struct HotbarState {
    std::array<Block, kHotbarSlots> slots{};  // Air = empty slot
    int selected = 0;
    bool visible = false;
    float nameTimer = 0.0f;  // seconds the held item's name stays up (set when it changes)
};

// Minecraft's automatic GUI scale: the largest whole number that still fits a 320 x 240 virtual screen.
int maxGuiScale(uint32_t width, uint32_t height);
// The GUI scale in use: the player's preference (Options > GUI Scale), never more than maxGuiScale.
int guiScale(uint32_t width, uint32_t height);
// 0 = automatic (the largest that fits), else that whole number.
void setGuiScalePreference(int scale);
int guiScalePreference();

// Builds UI quads in "GUI pixels": positions are scaled by a whole number and offset by an origin, so the
// pixel-art layout stays crisp at any resolution.
class UiBuilder {
public:
    using Color = glm::u8vec4;

    UiBuilder(std::vector<UiVertex>& out, glm::vec2 origin, float scale) : out_(out), origin_(origin), scale_(scale) {}

    glm::vec2 at(float x, float y) const { return origin_ + glm::vec2(x, y) * scale_; }
    float scale() const { return scale_; }

    // Any quad, corners in order around it (two triangles: 0-1-2, 0-2-3).
    void quad(const glm::vec2 (&p)[4], const glm::vec2 (&uv)[4], Color color, Color tint = Color(255), int layer = -1);
    // Axis-aligned rectangle in GUI pixels.
    void rect(float x, float y, float w, float h, Color color);
    // Rectangle outline of thickness t, drawn inside (x, y, w, h).
    void frame(float x, float y, float w, float h, float t, Color color);

    // A Minecraft-style inventory slot: an 18 x 18 recess with shadowed top/left and lit bottom/right edges.
    void slot(float x, float y);
    // A raised grey panel with a dark outline and bevelled edges.
    void panel(float x, float y, float w, float h);

    // A block's top texture as a flat size x size square (menu backgrounds), multiplied by color.
    void blockTile(float x, float y, float size, Block block, Color color);

    // An item icon in the 16 x 16 box at (x, y): blocks as small isometric cubes, plants as their sprite,
    // the torch as its stick.
    void itemIcon(float x, float y, Block block);

    // Text in the HUD's pixel font: 8 GUI pixels tall (glyphs are 7, plus descenders), with a drop shadow when
    // shadow is set. Returns the advance width.
    float text(float x, float y, std::string_view s, Color color, bool shadow = true);
    static float textWidth(std::string_view s);

private:
    void blockIcon(float x, float y, Block block);
    void plantIcon(float x, float y, Block block);
    void torchIcon(float x, float y);
    float glyphs(float x, float y, std::string_view s, Color color);

    std::vector<UiVertex>& out_;
    glm::vec2 origin_;
    float scale_;
};

// Appends a Minecraft-style hotbar centred at the bottom of a width x height framebuffer: nine slots, the
// selected one framed, blocks shown as small isometric cubes and torches as their sprite.
void buildHotbar(const HotbarState& hotbar, uint32_t width, uint32_t height, std::vector<UiVertex>& out);

// A short display name ("Oak Log") for a block.
const char* blockDisplayName(Block b);
