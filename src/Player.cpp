#include "Player.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double kMouseSensitivity = 0.0025;  // radians per pixel
constexpr double kGravity = 24.0;             // blocks / s^2, towards the planet centre
constexpr double kJumpSpeed = 8.0;            // ~1.3 block jump
constexpr double kTerminalSpeed = 78.0;
constexpr double kWalkSpeed = 4.5, kSprintSpeed = 8.0;
constexpr double kThirdPersonDistance = 4.0;  // as Minecraft
constexpr double kEps = 1e-4;

// Swimming: velocity eases towards a target instead of following gravity.
constexpr double kSwimSpeed = 3.0, kSwimSprintSpeed = 5.0;
constexpr double kSwimUpSpeed = 4.0, kSwimDownSpeed = 4.0, kSinkSpeed = 0.6;
constexpr double kWaterDrag = 3.0;        // 1/s: how fast velocity settles on the target
constexpr double kClimbOutSpeed = 10.0;   // jumping against a wall in water: enough to clear a 1-block bank

glm::dvec3 anyPerpendicular(const glm::dvec3& n) {
    const glm::dvec3 axis = std::abs(n.x) < 0.9 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0);
    return glm::normalize(glm::cross(n, axis));
}

}  // namespace

void Player::spawn(const glm::dvec3& dir) {
    const planet::LatticePos lp = planet::worldToLattice(glm::normalize(dir) * planet::kRadius);
    const int i = static_cast<int>(std::floor(lp.u)), j = static_cast<int>(std::floor(lp.v));
    // Over the sea, start floating at the surface rather than on the seabed.
    int h = std::max(terrain_.columnHeight(lp.face, i, j), planet::kSeaLevel);
    // Stand on top of a tree rather than inside its trunk (or the one beside it, the player being 0.6 wide).
    while (isSolid(terrain_.blockAt(lp.face, i, j, h)) || isSolid(terrain_.blockAt(lp.face, i, j, h + 1))) ++h;
    position_ = planet::latticeToWorld(lp.face, i + 0.5, j + 0.5, h + 0.001);
    velocity_ = glm::dvec3(0.0);
    forward_ = anyPerpendicular(up());
    pitch_ = 0.0;
}

glm::dvec3 Player::lookDir() const { return forward_ * std::cos(pitch_) + up() * std::sin(pitch_); }

glm::dvec3 Player::cameraPos() const {
    if (cameraMode == CameraMode::FirstPerson) return eye();
    const glm::dvec3 from = eye(), back = -cameraDir();
    if (cameraCache_.valid && cameraCache_.mode == cameraMode && cameraCache_.eye == from && cameraCache_.dir == back)
        return cameraCache_.pos;
    // Out from the eye, away from where the camera looks; pulled in short of any solid block. Several rays, the
    // centre and four offset ones, so the near plane's corners do not clip into a wall either. blockAt generates
    // the column each call, so a ray looks up each cell it crosses once, not every step.
    const glm::dvec3 side = glm::normalize(glm::cross(back, up())), vert = glm::cross(side, back);
    constexpr double kStep = 0.05, kMargin = 0.1;
    double dist = kThirdPersonDistance;
    const glm::dvec3 offsets[5] = {glm::dvec3(0.0), side * kMargin, -side * kMargin, vert * kMargin, -vert * kMargin};
    for (const glm::dvec3& o : offsets) {
        const glm::dvec3 start = from + o;
        glm::ivec4 lastCell(-1);
        for (double t = kStep; t <= dist; t += kStep) {
            const planet::LatticePos lp = planet::worldToLattice(start + back * t);
            const glm::ivec4 cell(lp.face, static_cast<int>(std::floor(lp.u)), static_cast<int>(std::floor(lp.v)),
                                  static_cast<int>(std::floor(lp.k)));
            if (cell == lastCell) continue;
            lastCell = cell;
            if (isSolid(terrain_.blockAt(cell.x, cell.y, cell.z, cell.w))) {
                dist = std::max(t - kMargin, 0.0);
                break;
            }
        }
    }
    cameraCache_ = {from, back, from + back * dist, cameraMode, true};
    return cameraCache_.pos;
}

double Player::altitude() const { return glm::length(position_) - planet::kRadius; }

void Player::update(double dt, const PlayerInput& input) {
    dt = std::min(dt, 0.05);
    const glm::dvec3 upDir = up();

    // Parallel-transport the heading: keep it tangent to the sphere as "up" changes underfoot.
    forward_ -= upDir * glm::dot(forward_, upDir);
    forward_ = glm::length(forward_) < 1e-6 ? anyPerpendicular(upDir) : glm::normalize(forward_);

    const double yaw = -input.lookDx * kMouseSensitivity;
    forward_ = glm::normalize(forward_ * std::cos(yaw) + glm::cross(upDir, forward_) * std::sin(yaw));
    pitch_ = std::clamp(pitch_ - input.lookDy * kMouseSensitivity, -1.55, 1.55);

    const glm::dvec3 right = glm::cross(forward_, upDir);
    glm::dvec3 wish = forward_ * double(input.forward - input.back) + right * double(input.right - input.left);
    if (glm::length(wish) > 0.0) wish = glm::normalize(wish);

    inWater_ = bodyInWater();
    if (flying) {
        // Speed scales with altitude so orbit is reachable in seconds and the surface stays controllable.
        const double speed = std::clamp(std::max(altitude(), 0.0) * 0.8 + 15.0, 15.0, 400000.0) *
                             (input.sprint ? 5.0 : 1.0);
        glm::dvec3 dir = wish + upDir * double(input.jump - input.down);
        if (glm::length(dir) > 1.0) dir = glm::normalize(dir);
        position_ += dir * speed * dt;
        velocity_ = glm::dvec3(0.0);
        onGround_ = false;
        return;
    }

    double vUp = glm::dot(velocity_, upDir);
    double speed;
    if (inWater_) {
        const double target = input.jump ? kSwimUpSpeed : input.down ? -kSwimDownSpeed : -kSinkSpeed;
        vUp += (target - vUp) * (1.0 - std::exp(-kWaterDrag * dt));
        if (input.jump && hitWall_) vUp = kClimbOutSpeed;  // pull out onto the bank
        speed = input.sprint ? kSwimSprintSpeed : kSwimSpeed;
    } else {
        vUp = std::max(vUp - kGravity * dt, -kTerminalSpeed);
        if (onGround_ && input.jump) vUp = kJumpSpeed;
        speed = input.sprint ? kSprintSpeed : kWalkSpeed;
    }
    velocity_ = wish * speed + upDir * vUp;
    moveWithCollision(velocity_ * dt);
}

bool Player::bodyInWater() const {
    const planet::LatticePos lp = planet::worldToLattice(position_ + up() * (kHeight * 0.5));
    return isFluid(terrain_.blockAt(lp.face, static_cast<int>(std::floor(lp.u)), static_cast<int>(std::floor(lp.v)),
                            static_cast<int>(std::floor(lp.k))));
}

// Collision runs in the lattice of the face under the player, where blocks are axis-aligned boxes:
// the world-space move is mapped through the local lattice basis, resolved one axis at a time
// (layer first), then mapped back. Short substeps keep the local linearisation accurate.
void Player::moveWithCollision(const glm::dvec3& delta) {
    onGround_ = false;
    hitWall_ = false;
    const int steps = std::max(1, static_cast<int>(std::ceil(glm::length(delta) / 0.35)));
    const glm::dvec3 sub = delta / static_cast<double>(steps);

    for (int s = 0; s < steps; ++s) {
        const planet::LatticePos lp = planet::worldToLattice(position_);
        const int f = lp.face;
        const glm::dvec3 eu = planet::latticeToWorld(f, lp.u + 0.5, lp.v, lp.k) - planet::latticeToWorld(f, lp.u - 0.5, lp.v, lp.k);
        const glm::dvec3 ev = planet::latticeToWorld(f, lp.u, lp.v + 0.5, lp.k) - planet::latticeToWorld(f, lp.u, lp.v - 0.5, lp.k);
        const glm::dvec3 ek = planet::latticeDir(f, lp.u, lp.v);
        const glm::dvec3 d = glm::inverse(glm::dmat3(eu, ev, ek)) * sub;
        const double hu = kRadius / glm::length(eu), hv = kRadius / glm::length(ev);
        const glm::dvec3 axisDir[3] = {glm::normalize(eu), glm::normalize(ev), ek};

        glm::dvec3 p(lp.u, lp.v, lp.k);
        const double half[3] = {hu, hv, 0.0};
        for (int axis : {2, 0, 1}) {
            if (d[axis] == 0.0) continue;
            p[axis] += d[axis];
            if (!collides(f, p, hu, hv)) continue;

            if (axis == 2) {
                if (d[axis] > 0.0) {
                    p.z = std::floor(p.z + kHeight - kEps) - kHeight;  // head hit a ceiling
                } else {
                    p.z = std::floor(p.z + kEps) + 1.0;  // landed
                    onGround_ = true;
                }
            } else {
                hitWall_ = true;
                if (d[axis] > 0.0) p[axis] = std::floor(p[axis] + half[axis] - kEps) - half[axis];
                else p[axis] = std::floor(p[axis] - half[axis] + kEps) + 1.0 + half[axis];
            }
            velocity_ -= axisDir[axis] * glm::dot(velocity_, axisDir[axis]);
        }
        position_ = planet::latticeToWorld(f, p.x, p.y, p.z);
    }
}

bool Player::collides(int face, const glm::dvec3& p, double hu, double hv) const {
    const int i0 = static_cast<int>(std::floor(p.x - hu + kEps)), i1 = static_cast<int>(std::floor(p.x + hu - kEps));
    const int j0 = static_cast<int>(std::floor(p.y - hv + kEps)), j1 = static_cast<int>(std::floor(p.y + hv - kEps));
    const int k0 = static_cast<int>(std::floor(p.z + kEps)), k1 = static_cast<int>(std::floor(p.z + kHeight - kEps));
    for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i) {
            const planet::Column c = planet::wrapColumn(face, i, j);
            const int h = terrain_.columnHeight(c);
            for (int k = k0; k <= k1; ++k)
                if (isSolid(terrain_.blockAt(c, h, k))) return true;
        }
    return false;
}

bool Player::overlaps(const Cell& cell) const {
    const glm::dvec3 center = planet::latticeToWorld(cell.face, cell.i + 0.5, cell.j + 0.5, cell.k + 0.5);
    const glm::dvec3 rel = center - position_;
    const double h = glm::dot(rel, up());
    const double horizontal = glm::length(rel - up() * h);
    return h > -0.5 && h < kHeight + 0.5 && horizontal < kRadius + 0.6;
}
