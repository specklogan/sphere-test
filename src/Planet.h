#pragma once

#include <glm/glm.hpp>

#include <cstdint>

// Cube-sphere voxel lattice.
//
// The planet is a cube projected onto a sphere. Each of the 6 cube faces holds an N x N grid of block
// columns; each column is split into 1-block-tall radial layers. A block is addressed by
// (face, i, j, k): i/j select the column on the face, k is the layer relative to sea level (layer 0 is
// the first layer above sea level, so the sea surface sits at radius kRadius).
//
// Continuous lattice coordinates (face, u, v, k) map to the planet-local position
//     normalize(n + tanWarp(u) * t1 + tanWarp(v) * t2) * (kRadius + k)
// where (t1, t2, n) is the face's right-handed basis. The tangent warp keeps cells close to square, and
// kRadius is chosen so cells at sea level are 1 x 1 x 1 at the centre of each face.
namespace planet {

inline constexpr int kFaceSize = 65536;   // columns per face edge (N)
inline constexpr int kChunkSize = 32;     // cells per LOD node edge
inline constexpr int kMaxLevel = 11;      // kChunkSize << kMaxLevel == kFaceSize
inline constexpr double kRadius = 2.0 * kFaceSize / 3.14159265358979323846;  // ~41722 blocks
inline constexpr int kSeaLevel = 0;

struct Face {
    glm::dvec3 normal, t1, t2;  // t1 x t2 == normal
};
const Face& face(int f);

// Continuous lattice point -> planet-local position. u/v outside [0, N] extrapolate past the face edge.
glm::dvec3 latticeDir(int face, double u, double v);  // unit direction
inline glm::dvec3 latticeToWorld(int face, double u, double v, double k) {
    return latticeDir(face, u, v) * (kRadius + k);
}

struct LatticePos {
    int face;
    double u, v, k;
};
LatticePos worldToLattice(const glm::dvec3& p);
// Lattice coordinates of a point on a given face, extended past its edges (the point must lie in the face's
// half-space, which holds for anything within a few hundred blocks of the face).
LatticePos projectToFace(int face, const glm::dvec3& p);

// Wraps a column index that may lie past a face edge onto the face that actually owns it.
struct Column {
    int face;
    int i, j;
};
Column wrapColumn(int face, int i, int j);

inline uint64_t columnKey(const Column& c) {
    return (static_cast<uint64_t>(c.face) << 40) | (static_cast<uint64_t>(c.i) << 20) | static_cast<uint64_t>(c.j);
}

inline Column columnFromKey(uint64_t key) {
    return {static_cast<int>(key >> 40), static_cast<int>((key >> 20) & 0xFFFFF), static_cast<int>(key & 0xFFFFF)};
}

inline int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

}  // namespace planet
