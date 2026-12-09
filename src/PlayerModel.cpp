#include "PlayerModel.h"
#include "Paths.h"

#include "BlockTextures.h"
#include "Player.h"

#include <stb/stb_image.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

namespace {

constexpr float kTexel = 0.9375f / 16.0f;  // blocks per model texel (Minecraft draws the player at 15/16 scale)
constexpr float kViewScale = 0.2f;         // first-person items are drawn shrunk towards the eye (see drawViewModel)
constexpr double kSwingSeconds = 0.3;      // Minecraft's 6 ticks
constexpr double kEquipSeconds = 0.2;
constexpr float kPi = glm::pi<float>();
const glm::u8vec3 kItemGrass{124, 189, 80};  // tint of grassy items and leaves held (no biome in the hand)

float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
uint8_t toSrgbByte(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::lround(s * 255.0f));
}

glm::mat4 rotX(float a) { return glm::rotate(glm::mat4(1.0f), a, glm::vec3(1, 0, 0)); }
glm::mat4 rotY(float a) { return glm::rotate(glm::mat4(1.0f), a, glm::vec3(0, 1, 0)); }
glm::mat4 rotZ(float a) { return glm::rotate(glm::mat4(1.0f), a, glm::vec3(0, 0, 1)); }
glm::mat4 move(float x, float y, float z) { return glm::translate(glm::mat4(1.0f), glm::vec3(x, y, z)); }
glm::mat4 scale(float s) { return glm::scale(glm::mat4(1.0f), glm::vec3(s)); }

// Angle from a to b about axis n (all unit, a and b perpendicular to n), positive counter-clockwise.
double signedAngle(const glm::dvec3& a, const glm::dvec3& b, const glm::dvec3& n) {
    return std::atan2(glm::dot(glm::cross(a, b), n), glm::dot(a, b));
}
glm::dvec3 rotateAbout(const glm::dvec3& v, const glm::dvec3& n, double a) {
    return v * std::cos(a) + glm::cross(n, v) * std::sin(a) + n * glm::dot(n, v) * (1.0 - std::cos(a));
}

struct MeshBuilder {
    MeshData mesh;

    // The quad p, p + du, p + du + dv, p + dv, facing n (wound counter-clockwise seen from that side).
    // uv: per corner, in the order above. flags: smoothNormal.w (kVertexTorch, kVertexLava or 0).
    void quad(glm::vec3 p, glm::vec3 du, glm::vec3 dv, glm::vec3 n, glm::u8vec3 rgb, int layer = -1,
              const std::array<glm::u16vec2, 4>& uv = {}, int8_t flags = 0) {
        const auto base = static_cast<uint32_t>(mesh.vertices.size());
        const glm::vec3 corners[4] = {p, p + du, p + du + dv, p + dv};
        for (int c = 0; c < 4; ++c) {
            Vertex v{};
            v.position = corners[c];
            v.normal = packNormal(n, layer);
            v.color = glm::u8vec4(rgb, packAoAlpha(1.0f, false));
            v.uv = uv[c];
            v.smoothNormal = glm::i8vec4(0, 0, 0, flags);
            mesh.vertices.push_back(v);
        }
        if (glm::dot(glm::cross(du, dv), n) > 0.0f)
            mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        else
            mesh.indices.insert(mesh.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
    }
};

// ---- The skin -------------------------------------------------------------------------------------------------

struct Skin {
    int width = 64, height = 64;
    std::vector<glm::u8vec4> texels;  // sRGB, a = coverage
    glm::u8vec4 at(int x, int y) const { return texels[static_cast<size_t>(y) * width + x]; }
};

Skin loadSkin() {
    const std::string path = paths::textureDir() + "player/skin.png";
    int w = 0, h = 0, channels = 0;
    stbi_uc* pixels = stbi_load(path.c_str(), &w, &h, &channels, 4);
    if (!pixels) throw std::runtime_error("Failed to load " + path + ": " + stbi_failure_reason());
    if (w != 64 || (h != 64 && h != 32)) {
        stbi_image_free(pixels);
        throw std::runtime_error(path + ": a player skin is 64x64 (or a legacy 64x32)");
    }
    Skin skin{w, h, {}};
    skin.texels.resize(static_cast<size_t>(w) * h);
    std::memcpy(skin.texels.data(), pixels, skin.texels.size() * 4);
    stbi_image_free(pixels);
    return skin;
}

// A box of the model, `size` texels from `lo` (part space: +y up, +z forward, +x the character's left), its faces
// skinned from the standard layout at (u, v). An overlay grows by `inflate` texels and skips see-through texels.
void skinBox(MeshBuilder& b, const Skin& skin, glm::vec3 lo, glm::ivec3 size, int u, int v, float inflate = 0.0f,
             bool overlay = false) {
    if (v + size.z + size.y > skin.height) return;  // a region a legacy skin does not have
    const glm::vec3 hi = lo + glm::vec3(size) + inflate;
    lo -= inflate;
    const glm::vec3 s = (hi - lo) / glm::vec3(size);  // one texel along each axis
    const int w = size.x, h = size.y, d = size.z;
    struct Face {
        int x, y, cols, rows;      // texture rectangle
        glm::vec3 p, du, dv, n;    // top-left corner (seen from outside), one texel right, one texel down
    };
    const Face faces[6] = {
        {u + d, v + d, w, h, {lo.x, hi.y, hi.z}, {s.x, 0, 0}, {0, -s.y, 0}, {0, 0, 1}},              // front
        {u + 2 * d + w, v + d, w, h, {hi.x, hi.y, lo.z}, {-s.x, 0, 0}, {0, -s.y, 0}, {0, 0, -1}},     // back
        {u, v + d, d, h, {lo.x, hi.y, lo.z}, {0, 0, s.z}, {0, -s.y, 0}, {-1, 0, 0}},                  // right
        {u + d + w, v + d, d, h, {hi.x, hi.y, hi.z}, {0, 0, -s.z}, {0, -s.y, 0}, {1, 0, 0}},          // left
        {u + d, v, w, d, {lo.x, hi.y, lo.z}, {s.x, 0, 0}, {0, 0, s.z}, {0, 1, 0}},                    // top
        {u + d + w, v, w, d, {lo.x, lo.y, lo.z}, {s.x, 0, 0}, {0, 0, s.z}, {0, -1, 0}},               // bottom
    };
    for (const Face& f : faces)
        for (int row = 0; row < f.rows; ++row)
            for (int col = 0; col < f.cols; ++col) {
                const glm::u8vec4 t = skin.at(f.x + col, f.y + row);
                if (overlay && t.a < 128) continue;
                // An overlay sits just off the base faces; push it out a hair more so the two never fight.
                const glm::vec3 p = f.p + f.du * float(col) + f.dv * float(row) + f.n * (overlay ? 0.01f : 0.0f);
                b.quad(p, f.du, f.dv, f.n, glm::u8vec3(t));
            }
}

// ---- Held items: built in a unit space, 1 block across, centred on the origin ------------------------------------

// A block as a cube, textured as in the world.
MeshData buildCube(Block block) {
    MeshBuilder b;
    struct Face {
        int dir;  // blockTexture's: 0..3 sides, 4 top, 5 bottom
        glm::vec3 p, du, dv, n;
    };
    const Face faces[6] = {
        {0, {-0.5f, 0.5f, 0.5f}, {1, 0, 0}, {0, -1, 0}, {0, 0, 1}},
        {1, {0.5f, 0.5f, -0.5f}, {-1, 0, 0}, {0, -1, 0}, {0, 0, -1}},
        {2, {0.5f, 0.5f, 0.5f}, {0, 0, -1}, {0, -1, 0}, {1, 0, 0}},
        {3, {-0.5f, 0.5f, -0.5f}, {0, 0, 1}, {0, -1, 0}, {-1, 0, 0}},
        {4, {-0.5f, 0.5f, -0.5f}, {1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
        {5, {-0.5f, -0.5f, 0.5f}, {1, 0, 0}, {0, 0, -1}, {0, -1, 0}},
    };
    const glm::u8vec3 tint = blockTinted(block) ? blockTint(block, kItemGrass) : glm::u8vec3(255);
    const int8_t flags = isLava(block) ? kVertexLava : 0;
    for (const Face& f : faces) {
        const BlockTex tex = iconTexture(block, f.dir);
        if (tex == BlockTex::None) {
            b.quad(f.p, f.du, f.dv, f.n, blockColor(block), -1, {}, flags);
            continue;
        }
        const std::array<glm::u16vec2, 4> uv = {glm::u16vec2(0, 0), glm::u16vec2(1, 0), glm::u16vec2(1, 1),
                                                glm::u16vec2(0, 1)};
        b.quad(f.p, f.du, f.dv, f.n, tint, static_cast<int>(tex), uv, flags);
    }
    return b.mesh;
}

// A plant as Minecraft draws an item: its texture at 16x16, each opaque texel a little block 1/16 thick, in the
// xy plane (image up = +y).
MeshData buildSprite(Block block, const std::vector<BlockTexTexels>& layers) {
    // Two-block plants show their flowering top, as their item.
    if (block == Block::TallGrassLower) block = Block::TallGrassUpper;
    if (block == Block::SunflowerLower) block = Block::SunflowerUpper;
    const BlockTexTexels& tex = layers[static_cast<size_t>(iconTexture(block, 0))];
    constexpr int kGrid = 16, kDown = kBlockTexSize / kGrid;
    std::array<glm::vec4, kGrid * kGrid> cells{};  // linear rgb, a = coverage
    for (int y = 0; y < kGrid; ++y)
        for (int x = 0; x < kGrid; ++x) {
            glm::vec3 sum(0.0f);
            float cover = 0.0f;
            for (int sy = 0; sy < kDown; ++sy)
                for (int sx = 0; sx < kDown; ++sx) {
                    const glm::vec4 t = tex[(y * kDown + sy) * kBlockTexSize + x * kDown + sx];
                    sum += glm::vec3(t) * t.a;
                    cover += t.a;
                }
            cells[y * kGrid + x] = glm::vec4(cover > 0.0f ? sum / cover : glm::vec3(0.0f), cover / (kDown * kDown));
        }
    glm::vec3 tint(1.0f);
    if (blockTinted(block)) {
        const glm::u8vec3 t = blockTint(block, kItemGrass);
        tint = glm::vec3(toLinear(t.r / 255.0f), toLinear(t.g / 255.0f), toLinear(t.b / 255.0f));
    }
    auto solid = [&](int x, int y) { return x >= 0 && y >= 0 && x < kGrid && y < kGrid && cells[y * kGrid + x].a >= 0.5f; };

    MeshBuilder b;
    constexpr float t = 1.0f / kGrid, half = 0.5f / kGrid;
    for (int y = 0; y < kGrid; ++y)
        for (int x = 0; x < kGrid; ++x) {
            if (!solid(x, y)) continue;
            const glm::vec3 c = glm::vec3(cells[y * kGrid + x]) * tint;
            const glm::u8vec3 rgb(toSrgbByte(c.r), toSrgbByte(c.g), toSrgbByte(c.b));
            const float x0 = -0.5f + x * t, y0 = 0.5f - y * t;
            b.quad({x0, y0, half}, {t, 0, 0}, {0, -t, 0}, {0, 0, 1}, rgb);
            b.quad({x0 + t, y0, -half}, {-t, 0, 0}, {0, -t, 0}, {0, 0, -1}, rgb);
            // Rims only where the neighbour is see-through: slightly darker, as the item's edge.
            const glm::u8vec3 rim = glm::u8vec3(glm::vec3(rgb) * 0.8f);
            if (!solid(x - 1, y)) b.quad({x0, y0, -half}, {0, 0, 2 * half}, {0, -t, 0}, {-1, 0, 0}, rim);
            if (!solid(x + 1, y)) b.quad({x0 + t, y0, half}, {0, 0, -2 * half}, {0, -t, 0}, {1, 0, 0}, rim);
            if (!solid(x, y - 1)) b.quad({x0, y0, -half}, {t, 0, 0}, {0, 0, 2 * half}, {0, 1, 0}, rim);
            if (!solid(x, y + 1)) b.quad({x0, y0 - t, half}, {t, 0, 0}, {0, 0, -2 * half}, {0, -1, 0}, rim);
        }
    return b.mesh;
}

// The torch: its world model's stick (2 x 10 texels of the 16-grid, flame on top), self-lit as in the world, placed
// in the unit space as its sprite would be (rows 6..16 of the image, so its foot is at y = -0.5).
MeshData buildTorch() {
    MeshBuilder b;
    const float g = 1.0f / kTorchModelGrid;
    const float x0 = -0.5f + kTorchTexelX * g, x1 = x0 + kTorchTexelWidth * g;
    const float yTop = 0.5f - kTorchTexelTop * g, yBottom = -0.5f;
    const float z0 = -kTorchTexelWidth * 0.5f * g, z1 = -z0;
    const auto u0 = static_cast<uint16_t>(kTorchTexelX), u1 = static_cast<uint16_t>(kTorchTexelX + kTorchTexelWidth);
    const auto v0 = static_cast<uint16_t>(kTorchTexelTop), v1 = static_cast<uint16_t>(kTorchModelGrid);
    const auto vCap = static_cast<uint16_t>(kTorchTexelTop + kTorchTexelWidth);
    using UV = std::array<glm::u16vec2, 4>;
    const UV side = {glm::u16vec2(u0, v0), glm::u16vec2(u1, v0), glm::u16vec2(u1, v1), glm::u16vec2(u0, v1)};
    const UV cap = {glm::u16vec2(u0, v0), glm::u16vec2(u1, v0), glm::u16vec2(u1, vCap), glm::u16vec2(u0, vCap)};
    const UV foot = {glm::u16vec2(u0, v1 - 2), glm::u16vec2(u1, v1 - 2), glm::u16vec2(u1, v1), glm::u16vec2(u0, v1)};
    const int layer = static_cast<int>(BlockTex::Torch);
    const float w = x1 - x0, h = yTop - yBottom;
    const glm::u8vec3 white(255);
    b.quad({x0, yTop, z1}, {w, 0, 0}, {0, -h, 0}, {0, 0, 1}, white, layer, side, kVertexTorch);
    b.quad({x1, yTop, z0}, {-w, 0, 0}, {0, -h, 0}, {0, 0, -1}, white, layer, side, kVertexTorch);
    b.quad({x1, yTop, z1}, {0, 0, -w}, {0, -h, 0}, {1, 0, 0}, white, layer, side, kVertexTorch);
    b.quad({x0, yTop, z0}, {0, 0, w}, {0, -h, 0}, {-1, 0, 0}, white, layer, side, kVertexTorch);
    b.quad({x0, yTop, z0}, {w, 0, 0}, {0, 0, w}, {0, 1, 0}, white, layer, cap, kVertexTorch);
    b.quad({x0, yBottom, z1}, {w, 0, 0}, {0, 0, -w}, {0, -1, 0}, white, layer, foot, kVertexTorch);
    return b.mesh;
}

}  // namespace

void PlayerModel::init(Renderer& renderer) {
    renderer_ = &renderer;
    const Skin skin = loadSkin();
    const bool legacy = skin.height == 32;  // no separate left limbs: they mirror the right ones' regions
    struct PartDef {
        glm::vec3 lo;  // box corner relative to the part's pivot
        glm::ivec3 size;
        glm::ivec2 base, overlay;
        float inflate;
    };
    const PartDef defs[PartCount] = {
        {{-4, 0, -4}, {8, 8, 8}, {0, 0}, {32, 0}, 0.5f},                                    // head
        {{-4, 0, -2}, {8, 12, 4}, {16, 16}, {16, 32}, 0.25f},                               // body
        {{-3, -10, -2}, {4, 12, 4}, {40, 16}, {40, 32}, 0.25f},                             // right arm
        {{-1, -10, -2}, {4, 12, 4}, legacy ? glm::ivec2(40, 16) : glm::ivec2(32, 48), {48, 48}, 0.25f},  // left arm
        {{-2, -12, -2}, {4, 12, 4}, {0, 16}, {0, 32}, 0.25f},                               // right leg
        {{-2, -12, -2}, {4, 12, 4}, legacy ? glm::ivec2(0, 16) : glm::ivec2(16, 48), {0, 48}, 0.25f},    // left leg
    };
    for (int p = 0; p < PartCount; ++p) {
        MeshBuilder b;
        const PartDef& d = defs[p];
        skinBox(b, skin, d.lo, d.size, d.base.x, d.base.y);
        if (!legacy || p == Head) skinBox(b, skin, d.lo, d.size, d.overlay.x, d.overlay.y, d.inflate, true);
        parts_[p] = renderer.uploadMesh(b.mesh);
    }
}

const PlayerModel::HeldMesh& PlayerModel::heldMesh(Block b) {
    auto it = heldMeshes_.find(static_cast<int>(b));
    if (it != heldMeshes_.end()) return it->second;
    HeldMesh m;
    if (b == Block::Torch) {
        m = {renderer_->uploadMesh(buildTorch()), HeldMesh::Kind::Sprite};
    } else if (isPlant(b)) {
        static const std::vector<BlockTexTexels> layers = loadBlockTextureTexels();  // once, on the first plant
        m = {renderer_->uploadMesh(buildSprite(b, layers)), HeldMesh::Kind::Sprite};
    } else if (b != Block::Air) {
        m = {renderer_->uploadMesh(buildCube(b)), HeldMesh::Kind::Cube};
    }
    return heldMeshes_.emplace(static_cast<int>(b), m).first->second;
}

void PlayerModel::update(double dt, const Player& player, Block held, bool swing) {
    dt = std::clamp(dt, 0.0, 0.1);
    const glm::dvec3 up = player.up(), look = player.forward();
    const glm::dvec3 pos = player.position();

    // Speed from the movement itself: flying moves the player without a velocity.
    glm::dvec3 moved = haveLast_ ? pos - lastPos_ : glm::dvec3(0.0);
    if (glm::length(moved) > 50.0) moved = glm::dvec3(0.0);  // a teleport
    lastPos_ = pos;
    haveLast_ = true;
    const glm::dvec3 horizontal = moved - up * glm::dot(moved, up);
    double speed = dt > 0.0 ? glm::length(horizontal) / dt : 0.0;
    if (animTest) speed = 4.5;

    // The body heading stays on the tangent plane as the player walks round the planet.
    bodyForward_ -= up * glm::dot(bodyForward_, up);
    bodyForward_ = glm::length(bodyForward_) < 1e-6 ? look : glm::normalize(bodyForward_);
    // Moving, the body turns towards the way it goes (walking backwards, away from it), as in Minecraft.
    if (speed > 0.5 && !animTest) {
        glm::dvec3 dir = horizontal / glm::length(horizontal);
        if (glm::dot(dir, look) < -0.1) dir = -dir;
        bodyForward_ = rotateAbout(bodyForward_, up, signedAngle(bodyForward_, dir, up) * (1.0 - std::exp(-10.0 * dt)));
    }
    // The head turns at most 50 degrees from the body; past that it drags the body round.
    constexpr double kMaxHeadYaw = glm::radians(50.0);
    const double headYaw = signedAngle(bodyForward_, look, up);
    if (std::abs(headYaw) > kMaxHeadYaw)
        bodyForward_ = rotateAbout(bodyForward_, up, headYaw - std::copysign(kMaxHeadYaw, headYaw));

    // Limb swing, eased in and out. The cadence follows the speed (capped: flying is fast), the stride saturates
    // at walking speed.
    const double target = std::min(speed * 0.22, 1.0) * (player.flying ? 0.5 : 1.0);
    limbAmount_ += (target - limbAmount_) * (1.0 - std::exp(-10.0 * dt));
    limbPhase_ += std::min(speed, 10.0) * 2.7 * dt;
    age_ += dt;
    swimming_ = player.inWater() && !player.onGround() && !player.flying;

    if (animTest && std::fmod(age_, 1.0) < dt) swing = true;
    if (swing && (swing_ < 0.0 || swing_ > 0.5)) swing_ = 0.0;  // a new swing restarts once past half way
    if (swing_ >= 0.0) {
        swing_ += dt / kSwingSeconds;
        if (swing_ >= 1.0) swing_ = -1.0;
    }

    if (held != held_) {
        held_ = held;
        equip_ = 0.0;
    }
    equip_ = std::min(1.0, equip_ + dt / kEquipSeconds);
    heldNow_ = heldMesh(held_);
}

float PlayerModel::heldLight() const {
    if (held_ == Block::Torch) return 1.0f;
    if (isLava(held_)) return 1.15f;  // Minecraft's lava is a level brighter than a torch
    return 0.0f;
}

glm::dvec3 PlayerModel::handPosition(const Player& player) const {
    // In front of the right hip, in the body's frame: close enough to the drawn hand for a light that reaches 13
    // blocks, and the same in either view.
    const glm::dvec3 up = player.up();
    const glm::dvec3 right = glm::cross(bodyForward_, up);
    return player.position() + up * 1.1 + right * 0.35 + bodyForward_ * 0.3;
}

glm::mat4 PlayerModel::heldInHand() const {
    // From the right arm's pivot (the shoulder); the fist is at (-1, -10, 0), the bottom of the arm.
    if (heldNow_.kind == HeldMesh::Kind::Cube)  // a small cube held out in front of the fist, turned 45 degrees
        return move(-1.0f, -11.0f, 2.0f) * rotX(-0.2f) * rotY(kPi * 0.25f) * scale(4.5f);
    // A sprite stands in the arm's plane, pointing forwards and up out of the fist.
    return move(-1.0f, -10.0f, 0.5f) * rotY(0.4f) * rotX(glm::radians(70.0f)) * rotY(-kPi * 0.5f) * scale(10.0f) *
           move(0.0f, 0.3f, 0.0f);
}

void PlayerModel::drawBody(const Player& player, const glm::dvec3& cam, std::vector<DrawCmd>& out) const {
    const glm::dvec3 up = player.up();
    const glm::dvec3 forward = bodyForward_;
    const glm::dvec3 left = glm::cross(up, forward);
    // Model space: texels, +x the character's left, +y up, +z the body's forward; the origin at the feet.
    glm::mat4 base(1.0f);
    base[0] = glm::vec4(glm::vec3(left) * kTexel, 0.0f);
    base[1] = glm::vec4(glm::vec3(up) * kTexel, 0.0f);
    base[2] = glm::vec4(glm::vec3(forward) * kTexel, 0.0f);
    base[3] = glm::vec4(glm::vec3(player.position() - cam), 1.0f);

    // Pose. Limb angles: positive swings the limb forwards (a rotation of -angle about +x).
    const float phase = static_cast<float>(limbPhase_), amount = static_cast<float>(limbAmount_);
    const float age = static_cast<float>(age_);
    float legR = std::cos(phase) * 1.2f * amount, legL = -legR;
    float armR = -std::cos(phase) * 0.9f * amount, armL = -armR;
    float rollR = -(std::cos(age * 1.8f) * 0.05f + 0.05f), rollL = -rollR;  // idle: arms drift out and back
    armR += std::sin(age * 1.34f) * 0.05f;
    armL -= std::sin(age * 1.34f) * 0.05f;
    if (swimming_) {  // flutter kick, and a slow stroke with the arms out
        legR = std::sin(age * 9.0f) * 0.35f;
        legL = -legR;
        armR = armL = 0.9f + std::sin(age * 3.0f) * 0.6f;
        rollR = -0.35f - std::sin(age * 3.0f) * 0.2f;
        rollL = -rollR;
    }
    if (heldNow_.mesh != kNoMesh) armR = armR * 0.5f + kPi * 0.1f;  // holding something: the arm comes up a little

    // The swing: the arm comes up and across in front, the body twisting with it.
    float bodyTwist = 0.0f, armYawR = 0.0f;
    if (swing_ >= 0.0) {
        const float p = static_cast<float>(swing_);
        bodyTwist = std::sin(std::sqrt(p) * kPi * 2.0f) * 0.2f;
        armYawR = bodyTwist * 2.0f;
        armR += std::sin(p * kPi) * (1.2f + 0.6f * static_cast<float>(player.pitch()));
        rollR += std::sin(p * kPi) * 0.4f;
    }

    const float headYaw = static_cast<float>(signedAngle(forward, player.forward(), up));
    const glm::mat4 twist = rotY(bodyTwist);
    const glm::mat4 xf[PartCount] = {
        base * move(0, 24, 0) * rotY(headYaw) * rotX(static_cast<float>(-player.pitch())),
        base * move(0, 12, 0) * twist,
        base * twist * move(-5, 22, 0) * rotY(armYawR) * rotX(-armR) * rotZ(rollR),
        base * twist * move(5, 22, 0) * rotX(-armL) * rotZ(rollL),
        base * move(-1.9f, 12, 0) * rotX(-legR),
        base * move(1.9f, 12, 0) * rotX(-legL),
    };
    for (int p = 0; p < PartCount; ++p) out.push_back({parts_[p], {xf[p], glm::vec4(1.0f, 1.0f, 1.0f, 0.0f)}});
    if (heldNow_.mesh != kNoMesh)
        out.push_back({heldNow_.mesh, {xf[RightArm] * heldInHand(), glm::vec4(1.0f, 1.0f, 1.0f, 0.0f)}});
}

// Fixed to the view, so drawn in a camera frame (x right, y up, z back), shrunk by kViewScale towards the eye: the
// picture is the same, but even the far end of the item is nearer than the player's radius, so it never clips into
// a wall the player stands against. (TAA treats anything this near as screen-fixed: see taa.comp.)
void PlayerModel::drawViewModel(const glm::dvec3& lookDir, const glm::dvec3& up, std::vector<DrawCmd>& out) const {
    const glm::vec3 f(lookDir);
    const glm::vec3 r = glm::normalize(glm::cross(f, glm::vec3(up)));
    const glm::vec3 u = glm::cross(r, f);
    glm::mat4 camera(1.0f);
    camera[0] = glm::vec4(r * kViewScale, 0.0f);
    camera[1] = glm::vec4(u * kViewScale, 0.0f);
    camera[2] = glm::vec4(-f * kViewScale, 0.0f);

    // Swing (Minecraft's curves), walking bob and the rise after switching items.
    const float p = swing_ >= 0.0 ? static_cast<float>(swing_) : 0.0f;
    const float sq = std::sin(std::sqrt(p) * kPi), sq2 = std::sin(std::sqrt(p) * kPi * 2.0f);
    const float sp = std::sin(p * kPi), spp = std::sin(p * p * kPi);
    const float phase = static_cast<float>(limbPhase_), amount = swimming_ ? 0.0f : static_cast<float>(limbAmount_);
    const glm::vec3 bob(std::sin(phase) * 0.03f * amount, -std::abs(std::cos(phase)) * 0.04f * amount, 0.0f);
    const float drop = -0.6f * static_cast<float>(1.0 - equip_);
    const glm::vec3 swingMove(-0.4f * sq, 0.2f * sq2, -0.2f * sp);
    const glm::vec4 white(1.0f, 1.0f, 1.0f, 0.0f);

    // The right arm, reaching in from the lower right towards the middle of the view: drawn holding an item too.
    // Its pose about the fist, at rest and through the swing.
    const bool holding = heldNow_.mesh != kNoMesh;
    const glm::vec3 hand = glm::vec3(0.44f, holding ? -0.44f : -0.38f, holding ? -0.78f : -0.85f) +
                           glm::vec3(0.0f, drop, 0.0f) + bob + swingMove * 0.8f;
    auto armPose = [](float sq, float spp) {
        return rotY(glm::radians(25.0f) - spp * 0.3f) * rotX(glm::radians(100.0f) - sq * 0.6f) *
               rotY(glm::radians(-20.0f));
    };
    const glm::mat4 fist = camera * move(hand.x, hand.y, hand.z) * armPose(sq, spp);
    out.push_back({parts_[RightArm], {fist * scale(kTexel) * move(1.0f, 10.0f, 0.0f), white}});
    if (!holding) return;

    // The item: placed in the view at rest, then carried rigidly by the arm through the swing (turned about the
    // fist by however far the arm has turned from its rest pose), with a little extra flourish of its own.
    const glm::vec3 at = glm::vec3(0.5f, -0.32f, -0.8f) - glm::vec3(0.44f, -0.44f, -0.78f);  // from the fist, at rest
    glm::mat4 m = fist * glm::inverse(armPose(0.0f, 0.0f)) * move(at.x, at.y, at.z) * rotX(-sq * glm::radians(30.0f));
    if (heldNow_.kind == HeldMesh::Kind::Cube) m = m * rotY(kPi * 0.25f) * rotX(glm::radians(25.0f)) * scale(0.28f);
    else m = m * rotY(glm::radians(-50.0f)) * rotZ(glm::radians(20.0f)) * scale(0.55f);
    out.push_back({heldNow_.mesh, {m, white}});
}
