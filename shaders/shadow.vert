#version 450

// Depth-only shadow caster: the push constant is the cascade's view-projection times the model matrix.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inFlags;  // smoothNormal: w * 127 in -125 .. -1 marks a plant (see mesh.vert)

layout(push_constant) uniform Push {
    mat4 mvp;
} pc;

void main() {
    int flags = int(round(inFlags.w * 127.0));
    // Plants cast no shadow (the caster pass has no alpha test): collapse them to a point off screen. (Faces
    // without any sky light are not drawn here at all: see MeshData::shadowIndexCount.)
    if (flags < 0 && flags > -126) {
        gl_Position = vec4(-2.0, -2.0, 0.5, 1.0);
        return;
    }
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
}
