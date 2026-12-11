#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

// 32-byte vertex shared by every mesh.
struct Vertex {
    glm::vec3 position;
    glm::i8vec4 normal;  // SNORM: xyz = normal, w = block texture layer + 1 (0 = untextured), negated if cut-out
    // UNORM: rgb = sRGB albedo (textured: tint), a = ambient occlusion and a dry/submerged flag (packAoAlpha;
    // 255 = unoccluded and dry).
    glm::u8vec4 color;
    glm::u16vec2 uv{0};  // texture coordinates in blocks (the texture repeats once per block)
    // Distant faces fade to these (see mesh.frag). SNORM: xyz = the terrain's smoothed surface normal
    // (0 = use `normal`). w = darkness, terrain sky light missing in eighths of a level (0 = open sky, 120 = none),
    // or kVertexTorch for torch faces: self-lit, uv in texels (1/16 block), not blocks, or plantFlags(darkness)
    // for cut-out plant quads: alpha-tested, coloured by the vertex colour, casting no shadow, or kVertexLava
    // for lava faces: self-lit as a whole.
    glm::i8vec4 smoothNormal{0};
    // UNORM: rgb = sRGB albedo the face fades to far away; a = whether that is set, and the block light (lava)
    // reaching the face (packFarAlpha).
    glm::u8vec4 farColor{0};
};
static_assert(sizeof(Vertex) == 32);
inline constexpr int8_t kVertexTorch = -127;
inline constexpr int8_t kVertexLava = -126;
// Darkness of a face with no sky light at any corner (the shaders read it as 120, no sky light): not drawn into
// the shadow maps.
inline constexpr int8_t kVertexUnlit = 121;

// Alpha bytes that carry a flag and a value that is interpolated across the face. The flag is the same at all
// four corners of a face, so the value stays in its half (with a margin of 4 for interpolation overshoot) and
// the shaders split them again (see mesh.vert).
// color.a: ambient occlusion (0..1, 1 = open) and whether the face looks into water.
inline uint8_t packAoAlpha(float ao, bool submerged) {
    const int v = static_cast<int>(ao * 120.0f + 0.5f);
    return static_cast<uint8_t>((submerged ? 4 : 132) + (v < 0 ? 0 : v > 120 ? 120 : v));
}
// farColor.a: whether the far colour is set, and the block light in eighths of a level (0..120).
inline uint8_t packFarAlpha(bool set, int blockLight) {
    return static_cast<uint8_t>((set ? 132 : 4) + (blockLight < 0 ? 0 : blockLight > 120 ? 120 : blockLight));
}
// Plant quads store their darkness (0..120) as -1 - darkness: negative, but never the torch's -127.
inline constexpr int8_t plantFlags(int darkness) { return static_cast<int8_t>(-1 - darkness); }

struct MeshData {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    // The shadow pass draws only the first this many indices: faces after them need no shadow (see kVertexUnlit).
    uint32_t shadowIndexCount = UINT32_MAX;
};

// ---- Terrain meshes for face pulling (terrain.vert) --------------------------------------------------------
// Terrain is not stored as vertices: each quad is one 32-byte face record, and the vertex shader rebuilds its four
// corners from the record and the node's corner table (gl_VertexIndex = face * 4 + corner, through a shared index
// buffer). Faces are grouped into clusters (one depth band, direction and segment each) that the GPU culls one by
// one before drawing (terrain_cull.comp). The layouts match terrain.glsl.

// Face kinds (TerrainFace word 0, bits 16-18).
enum class FaceKind : uint32_t { Cube = 0, Torch = 1, Lava = 2, Plant = 3 };

// word 0: cx (6 bits) | cy (6) << 6 | dir (3) << 12 | flip << 15 | kind (3) << 16 | cutout << 19 | submerged << 20 |
//         biome tint << 21 | far colour set << 22 | plant: second diagonal << 23, back side << 24 |
//         merged top faces: (width - 1) << 25, (height - 1) << 28, in cells (3 bits each)
// word 1: bottom layer (int16) | height in layers (uint16) << 16 (plants and torches: their cell's layer, 1)
// word 2: texture layer + 1 (8 bits, 0 = untextured) | AO per corner (2 bits each) << 8 | plant offset u, v
//         (int8 each, 127 = 0.2 blocks) << 16, << 24
// word 3: rgb (sRGB; biome-tinted: a scale for the corner's grass colour)
// word 4: darkness per corner (sky light missing in eighths of a level, 121 = unlit), one byte each
// word 5: block light per corner (eighths of a level), one byte each
// word 6: rgb far colour (sRGB)
// word 7: face normal (SNORM8 xyz)
struct TerrainFace {
    uint32_t w[8];
};
static_assert(sizeof(TerrainFace) == 32);

// A cell corner of the node, (C + 1)^2 of them: position = base + dir * layer (node-local, origin-relative).
struct TerrainCorner {
    glm::vec3 base;       // the corner on the sea-level sphere, relative to the node origin
    uint32_t smooth = 0;  // smoothed terrain normal, SNORM8 xyz (0: none)
    glm::vec3 dir;        // unit planet direction through the corner
    uint32_t tint = 0;    // biome grass colour (sRGB rgb), where a face needs it
};
static_assert(sizeof(TerrainCorner) == 32);

struct TerrainCluster {
    glm::vec3 center;  // bounding sphere, node-local
    float radius;
    glm::vec3 axis;    // normal cone: every face normal is within acos(cosAngle) of axis
    float cosAngle;    // < -1: no cone (faces seen from both sides)
    uint32_t firstFace, faceCount;
    uint32_t segment;  // TerrainSegment
    uint32_t pad = 0;
};
static_assert(sizeof(TerrainCluster) == 48);

// Faces are stored by segment, in this order. The main pass draws Unlit + Lit with the solid pipeline and
// Leaves + NoShadow with the cut-out one; the shadow pass draws Lit + Leaves (a contiguous range).
enum TerrainSegment : uint32_t { kSegUnlit = 0, kSegLit = 1, kSegLeaves = 2, kSegNoShadow = 3, kSegCount = 4 };
// Largest cluster (and so the shared index buffer: 6 indices per face).
inline constexpr uint32_t kMaxClusterFaces = 65536;

struct TerrainMesh {
    std::vector<TerrainCorner> corners;
    std::vector<TerrainCluster> clusters;
    std::vector<TerrainFace> faces;
    uint32_t segmentStart[kSegCount + 1]{};  // first face of each segment, then the face count
    int cellSize = 1;
    bool empty() const { return faces.empty(); }
    uint32_t shadowFirst() const { return segmentStart[kSegLit]; }
    uint32_t shadowCount() const { return segmentStart[kSegNoShadow] - segmentStart[kSegLit]; }
};

inline uint32_t packSnorm3(const glm::vec3& n) {
    const glm::ivec3 s = glm::ivec3(glm::round(glm::clamp(n, -1.0f, 1.0f) * 127.0f));
    return (uint32_t(uint8_t(int8_t(s.x)))) | (uint32_t(uint8_t(int8_t(s.y))) << 8) | (uint32_t(uint8_t(int8_t(s.z))) << 16);
}
inline uint32_t packRgb(glm::u8vec3 c) { return uint32_t(c.r) | (uint32_t(c.g) << 8) | (uint32_t(c.b) << 16); }

// textureLayer: the block texture array layer, or -1 for none. cutout: the texture's gaps are alpha-tested away
// (leaves; plants are marked by plantFlags instead).
inline glm::i8vec4 packNormal(const glm::vec3& n, int textureLayer = -1, bool cutout = false) {
    const glm::vec3 s = glm::round(glm::clamp(n, -1.0f, 1.0f) * 127.0f);
    return {static_cast<int8_t>(s.x), static_cast<int8_t>(s.y), static_cast<int8_t>(s.z),
            static_cast<int8_t>(cutout ? -(textureLayer + 1) : textureLayer + 1)};
}

// Unit-radius UV sphere centred at the origin, white, counter-clockwise outward-facing triangles.
MeshData generateUVSphere(uint32_t stacks, uint32_t slices);
// Capped cylinder standing on the origin along +Y, white.
MeshData generateCylinder(float radius, float height, uint32_t slices);
