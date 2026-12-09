#version 450

// HUD: flat colours and block textures, alpha-blended over the tonemapped image. The swapchain is sRGB, so
// colours are written linear.
layout(set = 0, binding = 12) uniform sampler2DArray blockTextures;

layout(location = 0) in vec2 inUV;
layout(location = 1) in vec4 inColor;
layout(location = 2) in vec3 inTint;
layout(location = 3) flat in int inLayer;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 color = inColor;
    // Derivatives taken outside the branch. Icons are 16 GUI pixels drawing 64-texel textures, so at small GUI
    // scales they are minified: the mip follows the footprint (nearest texels when magnified, as in the world).
    vec2 dx = dFdx(inUV), dy = dFdy(inUV);
    if (inLayer >= 0) {
        // Bit 0x100 marks a cut-out sprite (a plant): alpha is coverage and the tint colours the whole texture.
        bool cutout = (inLayer & 0x100) != 0;
        vec4 tex = textureGrad(blockTextures, vec3(inUV, float(inLayer & 0xff)), dx, dy);
        if (cutout) {
            if (tex.a < 0.5) discard;
            color.rgb *= tex.rgb * inTint;
        } else {
            color.rgb *= tex.rgb * mix(vec3(1.0), inTint, tex.a);
        }
    }
    outColor = color;
}
