#version 450
#extension GL_GOOGLE_include_directive : require

#include "common.glsl"
#include "atmosphere.glsl"
#include "noise.glsl"
#include "sky_bodies.glsl"

// Sky behind everything: drawn as a fullscreen triangle at depth 0 with an EQUAL depth test, so only pixels
// no geometry covered are shaded. Back to front: stars and the Milky Way, the sun, the moon in front of both,
// meteors burning up in the air; all dimmed by the air in front of them, then the sunlit and moonlit sky.
layout(location = 0) in vec3 inRay;
layout(location = 0) out vec4 outColor;

void main() {
    vec3 dir = normalize(inRay);
    vec3 up = normalize(frame.cameraPos.xyz);
    float pix = pixelAngle();

    vec3 sky = skyRadiance(dir);
    vec3 T = viewTransmittance(dir);  // 0 where the planet is in the way
    if (max(T.r, max(T.g, T.b)) <= 0.0) {
        outColor = vec4(sky, 1.0);
        return;
    }

    // Stars fade out as the sky brightens: lost in twilight, in a moonlit haze, and by day.
    float darkness = 1.0 - smoothstep(0.0025, 0.03, luma(sky));

    // Discs low on the horizon are lifted and squashed by refraction.
    vec3 bodyDir = unrefract(dir, up);
    float moonCover;
    vec3 moon = moonDisc(bodyDir, pix, moonCover);
    vec3 space = sunDisc(bodyDir, pix) * (1.0 - moonCover) + moon;
    if (darkness > 0.0) {
        vec3 c = vec3(dot(frame.celestialRow[0].xyz, dir), dot(frame.celestialRow[1].xyz, dir),
                      dot(frame.celestialRow[2].xyz, dir));
        space += starField(dir, c, up, pix) * darkness * (1.0 - moonCover);
        if (frame.skyParams.w > 0.0) space += meteorRadiance(dir, pix) * darkness;
    }
    outColor = vec4(sky + sunAureole(dir) + space * T, 1.0);
}
