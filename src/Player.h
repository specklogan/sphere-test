#pragma once

#include "Physics.h"
#include "Terrain.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

struct PlayerInput {
    bool forward = false, back = false, left = false, right = false;
    bool jump = false, down = false, sprint = false;
    double lookDx = 0.0, lookDy = 0.0;  // mouse delta in pixels
};

// A 0.6 x 1.8 cylinder walking on the planet. Everything is in the planet's rotating local frame;
// "up" is always away from the planet centre and gravity pulls towards it.
class Player {
public:
    static constexpr double kRadius = 0.3;
    static constexpr double kHeight = 1.8;
    static constexpr double kEyeHeight = 1.6;

    explicit Player(const Terrain& terrain) : terrain_(terrain) {}

    // Places the player on the surface of the column under the given planet direction.
    void spawn(const glm::dvec3& dir);
    void update(double dt, const PlayerInput& input);
    // Debug: hover at an altitude above the current spot, looking down by `pitch` radians.
    void hoverAt(double altitude, double pitch) {
        position_ = up() * (planet::kRadius + altitude);
        pitch_ = -pitch;
        flying = true;
    }

    // Debug: stand (flying, so as not to fall) on layer k of a column.
    void placeAt(int face, int i, int j, int k) {
        position_ = planet::latticeToWorld(face, i + 0.5, j + 0.5, k + 0.001);
        velocity_ = glm::dvec3(0.0);
        flying = true;
    }

    // Loading a save: puts the player back exactly as saved.
    void restore(const glm::dvec3& position, const glm::dvec3& velocity, const glm::dvec3& forward, double pitch) {
        position_ = position;
        velocity_ = velocity;
        const glm::dvec3 horizontal = forward - up() * glm::dot(forward, up());
        forward_ = glm::dot(horizontal, horizontal) > 1e-12 ? glm::normalize(horizontal) : forward_;
        pitch_ = pitch;
    }

    // Debug: look up (positive) or down (negative) by `pitch` radians.
    void setPitch(double pitch) { pitch_ = pitch; }
    // Debug: look along a planet-local direction.
    void lookAlong(const glm::dvec3& dir) {
        const glm::dvec3 horizontal = dir - up() * glm::dot(dir, up());
        if (glm::dot(horizontal, horizontal) > 1e-12) forward_ = glm::normalize(horizontal);
        pitch_ = std::asin(std::clamp(glm::dot(glm::normalize(dir), up()), -1.0, 1.0));
    }

    glm::dvec3 up() const { return glm::normalize(position_); }
    glm::dvec3 forward() const { return forward_; }  // horizontal heading
    glm::dvec3 position() const { return position_; }  // feet
    glm::dvec3 eye() const { return position_ + up() * kEyeHeight; }
    glm::dvec3 lookDir() const;
    double pitch() const { return pitch_; }  // radians, up positive
    // The view (F5): first person, third person from behind, or third person from the front looking back.
    glm::dvec3 cameraPos() const;  // eye, or pulled in from kThirdPersonDistance where blocks are in the way
    glm::dvec3 cameraDir() const { return cameraMode == CameraMode::Front ? -lookDir() : lookDir(); }
    double altitude() const;       // above sea level

    glm::dvec3 velocity() const { return velocity_; }
    bool onGround() const { return onGround_; }
    bool inWater() const { return inWater_; }  // body centre is in a water block: swimming

    enum class CameraMode : int { FirstPerson = 0, Behind = 1, Front = 2 };
    bool flying = false;
    CameraMode cameraMode = CameraMode::FirstPerson;
    bool thirdPerson() const { return cameraMode != CameraMode::FirstPerson; }

    using Cell = BlockCell;
    using RayHit = BlockRayHit;
    std::optional<RayHit> raycast(double maxDistance) const { return raycastBlocks(terrain_, eye(), lookDir(), maxDistance); }
    bool overlaps(const Cell& cell) const;

private:
    void moveWithCollision(const glm::dvec3& delta);
    bool collides(int face, const glm::dvec3& p, double hu, double hv) const;
    bool bodyInWater() const;

    const Terrain& terrain_;
    glm::dvec3 position_{planet::kRadius, 0.0, 0.0};
    glm::dvec3 velocity_{0.0};
    glm::dvec3 forward_{0.0, 1.0, 0.0};
    double pitch_ = 0.0;
    bool onGround_ = false;
    bool hitWall_ = false;  // a horizontal move was blocked last step
    bool inWater_ = false;
    // cameraPos() marches rays through the terrain: kept for as long as the eye, view and mode stay the same
    // (it is asked for several times a frame). Block edits under the camera are rare enough to wait for a move.
    mutable struct {
        glm::dvec3 eye{0.0}, dir{0.0}, pos{0.0};
        CameraMode mode = CameraMode::FirstPerson;
        bool valid = false;
    } cameraCache_;
};
