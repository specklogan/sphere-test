#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"

// HDR scene -> display: exposure, bloom, ACES filmic fit (Narkowicz), dithered. The sRGB swapchain encodes.
layout(set = 1, binding = 1) uniform sampler2D hdrImage;
layout(location = 0) out vec4 outColor;

vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec3 hdr = texelFetch(hdrImage, px, 0).rgb;
    if (frame.taa.w > 0.0) {
        // Contrast-adaptive sharpening (after AMD's CAS) against the softness TAA's resampling leaves: a negative
        // lobe from the four neighbours, weaker where local contrast is already high, and never past their range.
        ivec2 maxPx = ivec2(frame.viewport.xy) - 1;
        vec3 n = texelFetch(hdrImage, clamp(px + ivec2(0, -1), ivec2(0), maxPx), 0).rgb;
        vec3 s = texelFetch(hdrImage, clamp(px + ivec2(0, 1), ivec2(0), maxPx), 0).rgb;
        vec3 w = texelFetch(hdrImage, clamp(px + ivec2(-1, 0), ivec2(0), maxPx), 0).rgb;
        vec3 e = texelFetch(hdrImage, clamp(px + ivec2(1, 0), ivec2(0), maxPx), 0).rgb;
        vec3 lo = min(hdr, min(min(n, s), min(w, e)));
        vec3 hi = max(hdr, max(max(n, s), max(w, e)));
        // Contrast in display terms (Reinhard of the exposed value), so sky and shade sharpen alike.
        float lumLo = dot(lo, vec3(0.2126, 0.7152, 0.0722)) * frame.misc.x;
        float lumHi = dot(hi, vec3(0.2126, 0.7152, 0.0722)) * frame.misc.x;
        float contrast = lumHi / (1.0 + lumHi) - lumLo / (1.0 + lumLo);
        float amount = frame.taa.w * clamp(1.0 - contrast * 2.0, 0.0, 1.0);
        vec3 sharpened = hdr + (4.0 * hdr - (n + s + w + e)) * amount * 0.25;
        hdr = clamp(sharpened, lo, hi);
    }
    hdr *= frame.misc.x;
    if (frame.detail.z > 0.0) {
        // Bloom (bloom.comp, already exposed): four bilinear taps around the pixel smooth the half-res upsample.
        vec2 uv = gl_FragCoord.xy * frame.viewport.zw;
        vec2 o = frame.viewport.zw;
        vec3 glow = textureLod(bloomTex, uv + vec2(-o.x, -o.y), 0.0).rgb + textureLod(bloomTex, uv + vec2(o.x, -o.y), 0.0).rgb +
                    textureLod(bloomTex, uv + vec2(-o.x, o.y), 0.0).rgb + textureLod(bloomTex, uv + vec2(o.x, o.y), 0.0).rgb;
        hdr += glow * 0.25 * frame.detail.z;
    }
    vec3 color = aces(hdr);
    // Dither below one 8-bit step in sRGB space, scaled for the linear output: hides banding in the sky.
    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;
    vec3 srgbStep = 2.2 * pow(max(color, vec3(1e-4)), vec3(1.0 - 1.0 / 2.2)) / 255.0;
    outColor = vec4(max(color + noise * srgbStep, 0.0), 1.0);
}
