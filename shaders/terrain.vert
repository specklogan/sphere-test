#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "terrain.glsl"

// Face pulling: no vertex attributes. gl_InstanceIndex is the node's slot in the node table (the draw's
// firstInstance), gl_VertexIndex = face * 4 + corner (a shared index buffer, offset by the cluster's first face).
// The outputs match mesh.vert's, for mesh.frag.

layout(push_constant) uniform Push {
    uvec2 nodeTable;
    layout(offset = 64) vec4 color;  // mesh.frag's tint (white here)
} pc;

layout(location = 0) out vec3 outRelPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec4 outColor;
layout(location = 3) out vec2 outUV;
layout(location = 4) flat out int outLayer;
layout(location = 5) out vec3 outSmoothNormal;
layout(location = 6) out vec4 outFarColor;
layout(location = 7) flat out int outTorch;
layout(location = 8) out float outSky;
layout(location = 9) flat out int outPlant;
layout(location = 10) flat out int outCutout;
layout(location = 11) flat out int outSubmerged;
layout(location = 12) out float outBlockLight;
layout(location = 13) flat out uvec4 outCorners;
layout(location = 14) out vec2 outQuadST;

void main() {
    TerrainNode node = loadNode(pc.nodeTable, uint(gl_InstanceIndex));
    uint face = uint(gl_VertexIndex) >> 2;
    U4Buf faces = U4Buf(node.faces);
    uvec4 w0 = faces.v[face * 2u], w1 = faces.v[face * 2u + 1u];
    FaceVertex fv = faceVertex(node.corners, w0, w1, gl_VertexIndex & 3, node.cellSize);
    int c = fv.corner;
    uint bits = w0.x;
    uint kind = fv.kind;

    vec3 rel = nodeOffset(node, frame.camHi, frame.camLo) + fv.pos;
    outRelPos = rel;
    vec3 normal = unpackSnorm3(w1.w);
    outNormal = normal;
    outSmoothNormal = normal;
    if (kind == KIND_CUBE || kind == KIND_LAVA) {
        vec3 s = unpackSnorm3(loadCorner(node.corners, fv.cornerIndex).smoothN);
        if (dot(s, s) > 0.25) outSmoothNormal = s;
    }

    // Colour: the record's, or the corner's grass colour scaled by it (biome tints).
    vec3 rgb = unpackRgb(w0.w);
    if ((bits & (1u << 21)) != 0u) rgb = floor(rgb * unpackRgb(loadCorner(node.corners, fv.cornerIndex).tint) / 255.0);
    uint aoCode = (w0.z >> (8 + 2 * c)) & 3u;
    float ao = kind == KIND_PLANT ? (aoCode == 0u ? 0.59 : 1.0) : float(aoCode) / 3.0;
    outColor = vec4(pow(rgb / 255.0, vec3(2.2)), ao);
    outSubmerged = (bits & (1u << 20)) != 0u ? 1 : 0;
    outFarColor = vec4(pow(unpackRgb(w1.z) / 255.0, vec3(2.2)), (bits & (1u << 22)) != 0u ? 1.0 : 0.0);

    float darkness = float((w1.x >> (8 * c)) & 0xffu);
    outTorch = kind == KIND_TORCH ? 1 : kind == KIND_LAVA ? 2 : 0;
    outPlant = kind == KIND_PLANT ? 1 : 0;
    outSky = kind == KIND_TORCH ? 1.0 : kind == KIND_LAVA ? 0.0 : clamp(1.0 - darkness / 120.0, 0.0, 1.0);
    outBlockLight = clamp(float((w1.y >> (8 * c)) & 0xffu) / 120.0, 0.0, 1.0);
    // Cube faces blend AO and light bilinearly in mesh.frag (no crease along the triangle split): every vertex
    // passes all four corners' values, and its own place in the quad (corners counter-clockwise from (0, 0)).
    bool bilinear = kind == KIND_CUBE;
    outCorners = uvec4((w0.z >> 8) & 0xffu, w1.x, w1.y, bilinear ? 1u : 0u);
    outQuadST = vec2(c == 1 || c == 2 ? 1.0 : 0.0, c >= 2 ? 1.0 : 0.0);
    outLayer = int(w0.z & 0xffu) - 1;
    outCutout = (bits & (1u << 19)) != 0u ? 1 : 0;

    // Texture coordinates in blocks (torches: in texels of torch.png, then to blocks).
    ivec3 o = FACE_CORNERS[fv.dir * 4 + c];
    int dir = fv.dir;
    int tu = dir == 0 ? o.y : dir == 1 ? 1 - o.y : dir == 2 ? 1 - o.x : o.x;
    if (kind == KIND_PLANT) {
        outUV = vec2(c == 1 || c == 2 ? 1.0 : 0.0, c < 2 ? 1.0 : 0.0);
    } else if (kind == KIND_TORCH) {
        const float X = 7.0, TOP = 6.0, W = 2.0, H = 10.0;  // kTorchTexel*
        float tv = dir < 4 ? (o.z != 0 ? TOP : TOP + H) : dir == 4 ? TOP + float(o.y) * W : TOP + H - W + float(o.y) * W;
        outUV = vec2(X + float(tu) * W, tv) / 16.0;
    } else {
        float s = float(node.cellSize);
        float height = float(w0.y >> 16);
        vec2 span = vec2(faceSpan(bits));
        outUV = dir < 4 ? vec2(float(tu) * s, o.z != 0 ? 0.0 : height) : vec2(float(o.x) * s * span.x, float(o.y) * s * span.y);
    }
    gl_Position = frame.viewProj * vec4(rel, 1.0);
}
