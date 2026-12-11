// Terrain face pulling: node table, face records, corner tables and clusters, read through buffer device
// addresses. The layouts match TerrainFace / TerrainCorner / TerrainCluster in src/Mesh.h and the node table
// written by Renderer::uploadTerrain.
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer U4Buf { uvec4 v[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer F4Buf { vec4 v[]; };

const int TERRAIN_CHUNK = 32;         // planet::kChunkSize
const int CORNER_ROW = TERRAIN_CHUNK + 1;
const uint NODE_STRIDE = 6u;          // uvec4s per node table entry

const uint KIND_CUBE = 0u, KIND_TORCH = 1u, KIND_LAVA = 2u, KIND_PLANT = 3u;

struct TerrainNode {
    uvec2 faces, corners, clusters;
    uint clusterCount;
    uint cellSize;
    vec3 originHi, originLo;  // node origin (planet-local), split into float high and low parts
    vec4 bounds;              // origin-relative bounding sphere
    uint shadowFirst, shadowCount;
};

TerrainNode loadNode(uvec2 table, uint slot) {
    U4Buf t = U4Buf(table);
    uint b = slot * NODE_STRIDE;
    uvec4 a0 = t.v[b], a1 = t.v[b + 1u], a2 = t.v[b + 2u], a3 = t.v[b + 3u], a4 = t.v[b + 4u], a5 = t.v[b + 5u];
    TerrainNode n;
    n.faces = a0.xy;
    n.corners = a0.zw;
    n.clusters = a1.xy;
    n.clusterCount = a1.z;
    n.cellSize = a1.w;
    n.originHi = uintBitsToFloat(a2.xyz);
    n.originLo = uintBitsToFloat(a3.xyz);
    n.bounds = uintBitsToFloat(a4);
    n.shadowFirst = a5.x;
    n.shadowCount = a5.y;
    return n;
}

// The node origin relative to the camera: the high and low parts are subtracted separately, so the result keeps
// double precision's accuracy for nodes 40k blocks from the planet centre.
vec3 nodeOffset(TerrainNode n, vec4 camHi, vec4 camLo) {
    return (n.originHi - camHi.xyz) + (n.originLo - camLo.xyz);
}

// Corner offsets (u, v, layer) of each face direction, counter-clockwise seen from outside (ChunkMesher's
// kFaceCorners).
const ivec3 FACE_CORNERS[24] = ivec3[24](
    ivec3(1, 0, 0), ivec3(1, 1, 0), ivec3(1, 1, 1), ivec3(1, 0, 1),
    ivec3(0, 0, 0), ivec3(0, 0, 1), ivec3(0, 1, 1), ivec3(0, 1, 0),
    ivec3(0, 1, 0), ivec3(0, 1, 1), ivec3(1, 1, 1), ivec3(1, 1, 0),
    ivec3(0, 0, 0), ivec3(1, 0, 0), ivec3(1, 0, 1), ivec3(0, 0, 1),
    ivec3(0, 0, 1), ivec3(1, 0, 1), ivec3(1, 1, 1), ivec3(0, 1, 1),
    ivec3(0, 0, 0), ivec3(0, 1, 0), ivec3(1, 1, 0), ivec3(1, 0, 0));

struct TerrainCorner {
    vec3 base;   // on the sea-level sphere, node-local
    uint smoothN; // SNORM8 xyz
    vec3 dir;
    uint tint;   // sRGB rgb
};

TerrainCorner loadCorner(uvec2 corners, int index) {
    F4Buf c = F4Buf(corners);
    vec4 a = c.v[index * 2], b = c.v[index * 2 + 1];
    return TerrainCorner(a.xyz, floatBitsToUint(a.w), b.xyz, floatBitsToUint(b.w));
}

vec3 unpackSnorm3(uint p) {
    return clamp(vec3(ivec3(int(p << 24) >> 24, int(p << 16) >> 24, int(p << 8) >> 24)) / 127.0, -1.0, 1.0);
}
vec3 unpackRgb(uint p) { return vec3(p & 0xffu, (p >> 8) & 0xffu, (p >> 16) & 0xffu); }

// A point at fractional cell coordinates (u, v in the cell [0, 1], beyond for small overhangs) and a layer:
// interpolated between the cell's four corners (exact to well under a millionth of a block inside one cell).
vec3 cellPoint(uvec2 corners, int cx, int cy, float u, float v, float layer) {
    int i = cy * CORNER_ROW + cx;
    TerrainCorner c00 = loadCorner(corners, i), c10 = loadCorner(corners, i + 1);
    TerrainCorner c01 = loadCorner(corners, i + CORNER_ROW), c11 = loadCorner(corners, i + CORNER_ROW + 1);
    vec3 base = mix(mix(c00.base, c10.base, u), mix(c01.base, c11.base, u), v);
    vec3 dir = mix(mix(c00.dir, c10.dir, u), mix(c01.dir, c11.dir, u), v);
    return base + dir * layer;
}

// Cells a cube face record covers along u and v (greedy-merged top faces; 1 x 1 otherwise).
ivec2 faceSpan(uint bits) { return ivec2(int((bits >> 25) & 7u) + 1, int((bits >> 28) & 7u) + 1); }

// Decoded face corner: everything a vertex needs.
struct FaceVertex {
    vec3 pos;  // node-local
    uint kind;
    int dir;
    int cornerIndex;  // corner table entry of this vertex (cube faces), else the cell's first corner
    int corner;       // 0..3 after flips
    uvec4 w0, w1;
};

// Position of corner `corner` (0..3, the vertex's place in the quad) of face record (w0, w1).
FaceVertex faceVertex(uvec2 corners, uvec4 w0, uvec4 w1, int corner, uint cellSize) {
    FaceVertex fv;
    fv.w0 = w0;
    fv.w1 = w1;
    uint bits = w0.x;
    int cx = int(bits & 63u), cy = int((bits >> 6) & 63u);
    fv.dir = int((bits >> 12) & 7u);
    fv.kind = (bits >> 16) & 7u;
    int bottom = int(w0.y << 16) >> 16;
    int height = int(w0.y >> 16);
    if (fv.kind == KIND_PLANT) {
        if ((bits & (1u << 24)) != 0u) corner = (4 - corner) & 3;  // back side: the reverse winding
        fv.corner = corner;
        const float inset = 0.12;
        float offU = float(int(w0.z << 8) >> 24) / 127.0 * 0.2;
        float offV = float(int(w0.z) >> 24) / 127.0 * 0.2;
        float u0 = inset + offU, u1 = 1.0 - inset + offU;
        float v0 = inset + offV, v1 = 1.0 - inset + offV;
        bool second = (bits & (1u << 23)) != 0u;
        // Corners 0, 3 at (u0, second ? v1 : v0), corners 1, 2 at (u1, second ? v0 : v1).
        bool far = corner == 1 || corner == 2;
        float u = far ? u1 : u0;
        float v = (far != second) ? v1 : v0;
        float layer = float(bottom) + (corner >= 2 ? 1.0 : 0.0);
        fv.pos = cellPoint(corners, cx, cy, u, v, layer);
        fv.cornerIndex = cy * CORNER_ROW + cx;
        return fv;
    }
    if ((bits & (1u << 15)) != 0u) corner = (corner + 1) & 3;  // split along the other diagonal
    fv.corner = corner;
    ivec3 o = FACE_CORNERS[fv.dir * 4 + corner];
    if (fv.kind == KIND_TORCH) {
        const float halfW = 1.0 / 16.0;  // kTorchTexelWidth * 0.5 texels
        float u = o.x != 0 ? 0.5 + halfW : 0.5 - halfW;
        float v = o.y != 0 ? 0.5 + halfW : 0.5 - halfW;
        float layer = float(bottom) + (o.z != 0 ? 10.0 / 16.0 : 0.0);  // kTorchTexelHeight texels tall
        fv.pos = cellPoint(corners, cx, cy, u, v, layer);
        fv.cornerIndex = cy * CORNER_ROW + cx;
        return fv;
    }
    // Merged top faces (ChunkMesher::mergeTopFaces) span faceSpan(bits) cells: their far corners.
    ivec2 span = faceSpan(bits);
    fv.cornerIndex = (cy + o.y * span.y) * CORNER_ROW + (cx + o.x * span.x);
    TerrainCorner c = loadCorner(corners, fv.cornerIndex);
    fv.pos = c.base + c.dir * float(o.z != 0 ? bottom + height : bottom);
    return fv;
}
