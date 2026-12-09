// Occlusion test against this frame's depth pyramid (built from the clusters drawn in the early pass, see
// terrain_cull.comp). Expects pc.hizSize (level 0 size) and pc.hizLevels.
layout(set = 1, binding = 1) uniform sampler2D hiz;

// True when the sphere (camera-relative centre) lies wholly behind what the pyramid holds.
bool occludedByHiZ(vec3 center, float radius) {
    // Screen rectangle and nearest depth of the sphere's bounding box.
    vec2 lo = vec2(1.0), hi = vec2(-1.0);
    float nearest = 0.0;  // reversed-Z: larger is nearer
    for (int i = 0; i < 8; ++i) {
        vec3 corner = center + radius * vec3((i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0, (i & 4) != 0 ? 1.0 : -1.0);
        vec4 clip = frame.viewProj * vec4(corner, 1.0);
        if (clip.w <= 1e-3) return false;  // reaches behind the camera
        vec3 ndc = clip.xyz / clip.w;
        lo = min(lo, ndc.xy);
        hi = max(hi, ndc.xy);
        nearest = max(nearest, ndc.z);
    }
    vec2 uvLo = clamp(lo * 0.5 + 0.5, 0.0, 1.0);
    vec2 uvHi = clamp(hi * 0.5 + 0.5, 0.0, 1.0);
    vec2 base = vec2(pc.hizSize & 0xFFFFu, pc.hizSize >> 16);
    vec2 span = (uvHi - uvLo) * base;
    int level = max(int(ceil(log2(max(max(span.x, span.y), 1.0)))), 0);
    int maxLevel = int(pc.hizLevels) - 1;
    ivec2 t0, t1;
    for (;;) {  // the level where the rectangle touches at most 2x2 texels
        level = min(level, maxLevel);
        ivec2 size = textureSize(hiz, level);
        t0 = clamp(ivec2(uvLo * vec2(size)), ivec2(0), size - 1);
        t1 = clamp(ivec2(uvHi * vec2(size)), ivec2(0), size - 1);
        if ((t1.x - t0.x <= 1 && t1.y - t0.y <= 1) || level == maxLevel) break;
        ++level;
    }
    float farthest = 1.0;
    for (int y = t0.y; y <= t1.y; ++y)
        for (int x = t0.x; x <= t1.x; ++x) farthest = min(farthest, texelFetch(hiz, ivec2(x, y), level).r);
    return nearest < farthest;
}
