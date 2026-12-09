#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "terrain.glsl"

// Depth-only shadow caster for terrain face records (see terrain.vert). Draws cover the shadow segments only (lit
// faces and leaves): plants and faces without sky light are never drawn here.
layout(push_constant) uniform Push {
    mat4 viewProj;  // the cascade's, camera-relative
    uvec2 nodeTable;
} pc;

void main() {
    TerrainNode node = loadNode(pc.nodeTable, uint(gl_InstanceIndex));
    uint face = uint(gl_VertexIndex) >> 2;
    U4Buf faces = U4Buf(node.faces);
    FaceVertex fv = faceVertex(node.corners, faces.v[face * 2u], faces.v[face * 2u + 1u], gl_VertexIndex & 3, node.cellSize);
    gl_Position = pc.viewProj * vec4(nodeOffset(node, frame.camHi, frame.camLo) + fv.pos, 1.0);
}
