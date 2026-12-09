#pragma once

#include "Renderer.h"
#include "Terrain.h"

#include <glm/glm.hpp>

#include <array>
#include <unordered_map>
#include <vector>

class Player;

// The player's body, Minecraft-sized: head 8x8x8 texels, body 8x12x4, arms and legs 4x12x4, at 0.9375/16 block
// per texel (1.875 blocks tall). Skinned from textures/player/skin.png, in Minecraft's 64x64 skin layout (64x32
// legacy skins load too; overlay layers are drawn where opaque). Every skin texel is a flat-coloured quad, so the
// model needs nothing from the renderer beyond its ordinary mesh pipeline.
//
// Animated in C++ (it is presentation, not gameplay): the limbs swing with the distance walked, the body turns
// towards where the player moves and the head follows the view, the arms sway when idle, paddle when swimming, and
// the right arm swings on a break or place click. The selected hotbar block is held in the right hand: blocks as
// a small cube, plants as an extruded sprite (as Minecraft draws items), the torch as its stick.
// In first person only the hand, or the held item, is drawn, fixed to the view.
class PlayerModel {
public:
    void init(Renderer& renderer);
    // Advances the animation. held: the selected hotbar block (Air: empty hand). swing: a break/place click.
    void update(double dt, const Player& player, Block held, bool swing);
    // Third person: appends the body and the held item, relative to the camera.
    void drawBody(const Player& player, const glm::dvec3& cam, std::vector<DrawCmd>& out) const;
    // First person: the right hand or the held item, in front of the camera.
    void drawViewModel(const glm::dvec3& lookDir, const glm::dvec3& up, std::vector<DrawCmd>& out) const;
    // The light the held item gives (0: none; 1 = a placed torch's), and where it is: about the right hand.
    float heldLight() const;
    glm::dvec3 handPosition(const Player& player) const;
    // Debug (WORLDTHING_ANIM_TEST): walk on the spot and swing every second, for screenshots.
    bool animTest = false;

private:
    enum Part { Head, Body, RightArm, LeftArm, RightLeg, LeftLeg, PartCount };
    struct HeldMesh {
        MeshHandle mesh = kNoMesh;
        enum class Kind { None, Cube, Sprite } kind = Kind::None;  // the torch counts as a sprite
    };
    const HeldMesh& heldMesh(Block b);
    // The held item's transform (item unit space -> the hand), in model texels.
    glm::mat4 heldInHand() const;

    Renderer* renderer_ = nullptr;
    std::array<MeshHandle, PartCount> parts_{};
    std::unordered_map<int, HeldMesh> heldMeshes_;  // by block, built on first use

    // Animation state.
    glm::dvec3 bodyForward_{0.0};  // body heading, tangent to the planet
    glm::dvec3 lastPos_{0.0};
    bool haveLast_ = false;
    double limbPhase_ = 0.0;   // radians: advances with the distance walked
    double limbAmount_ = 0.0;  // 0 (still) .. 1 (walking)
    double age_ = 0.0;         // seconds: idle sway
    double swing_ = -1.0;      // 0..1 through an arm swing, < 0 when not swinging
    double equip_ = 1.0;       // 0..1: the held item rises into view after a change
    bool swimming_ = false;
    Block held_ = Block::Air;
    HeldMesh heldNow_;
};
