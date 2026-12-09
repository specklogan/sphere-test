#include "Planet.h"

#include <cmath>

namespace planet {

namespace {

constexpr double kQuarterPi = 0.78539816339744830962;

const Face kFaces[6] = {
    {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},    // +X
    {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},   // -X
    {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}},    // +Y
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},   // -Y
    {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},    // +Z
    {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},   // -Z
};

// Lattice coordinate [0, N] -> cube coordinate [-1, 1], tangent-warped.
double toCube(double u) { return std::tan((u / kFaceSize * 2.0 - 1.0) * kQuarterPi); }
// Inverse of toCube.
double fromCube(double c) { return (std::atan(c) / kQuarterPi + 1.0) * 0.5 * kFaceSize; }

}  // namespace

const Face& face(int f) { return kFaces[f]; }

glm::dvec3 latticeDir(int f, double u, double v) {
    const Face& fc = kFaces[f];
    return glm::normalize(fc.normal + toCube(u) * fc.t1 + toCube(v) * fc.t2);
}

LatticePos worldToLattice(const glm::dvec3& p) {
    const glm::dvec3 a = glm::abs(p);
    int f;
    if (a.x >= a.y && a.x >= a.z) f = p.x >= 0 ? 0 : 1;
    else if (a.y >= a.z) f = p.y >= 0 ? 2 : 3;
    else f = p.z >= 0 ? 4 : 5;

    const Face& fc = kFaces[f];
    const double d = glm::dot(p, fc.normal);
    return {f, fromCube(glm::dot(p, fc.t1) / d), fromCube(glm::dot(p, fc.t2) / d), glm::length(p) - kRadius};
}

LatticePos projectToFace(int f, const glm::dvec3& p) {
    const Face& fc = kFaces[f];
    const double d = glm::dot(p, fc.normal);
    return {f, fromCube(glm::dot(p, fc.t1) / d), fromCube(glm::dot(p, fc.t2) / d), glm::length(p) - kRadius};
}

Column wrapColumn(int f, int i, int j) {
    if (i >= 0 && i < kFaceSize && j >= 0 && j < kFaceSize) return {f, i, j};
    const LatticePos lp = worldToLattice(latticeDir(f, i + 0.5, j + 0.5));
    auto clampIndex = [](double x) {
        const int n = static_cast<int>(std::floor(x));
        return n < 0 ? 0 : (n >= kFaceSize ? kFaceSize - 1 : n);
    };
    return {lp.face, clampIndex(lp.u), clampIndex(lp.v)};
}

}  // namespace planet
