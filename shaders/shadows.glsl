// Cascaded sun shadow maps. Requires common.glsl.

// Visibility in cascade i, or -1 when rel is outside it (a cascade drawn a few frames ago may no longer
// cover the whole view after a fast turn).
float sampleCascade(int i, vec3 rel) {
    float SHADOW_SIZE = float(textureSize(shadowMap, 0).x);  // the Shadows setting picks the map size
    vec4 c = frame.cascadeVP[i] * vec4(rel, 1.0);
    vec2 uv = c.xy * 0.5 + 0.5;
    float margin = 2.0 / SHADOW_SIZE;
    if (any(lessThan(uv, vec2(margin))) || any(greaterThan(uv, vec2(1.0 - margin))) || c.z > 1.0) return -1.0;
    // Four bilinear compare taps (each a 2x2 PCF in hardware): a soft 4x4-texel footprint.
    const vec2 taps[4] = vec2[](vec2(-0.6, -1.4), vec2(1.4, -0.6), vec2(-1.4, 0.6), vec2(0.6, 1.4));
    float sum = 0.0;
    for (int k = 0; k < 4; ++k)
        sum += texture(shadowMap, vec4(uv + taps[k] / SHADOW_SIZE, float(i), c.z));
    return sum * 0.25;
}

// Sun visibility (0..1) at camera-relative position rel with surface normal N. Fades out past the last cascade.
float sunShadow(vec3 rel, vec3 N, float NdotL) {
    if (frame.misc.z < 0.5) return 1.0;
    vec3 forward = -vec3(frame.view[0][2], frame.view[1][2], frame.view[2][2]);
    float z = dot(rel, forward);
    float last = frame.cascadeSplits.w;
    if (z >= last) return 1.0;
    int i = 0;
    while (i < 3 && z > frame.cascadeSplits[i]) ++i;

    // Normal offset: more at grazing light, where acne would show.
    float offset = 1.5 + 2.0 * (1.0 - clamp(NdotL, 0.0, 1.0));
    float s = -1.0;
    for (; i < 4 && s < 0.0; ++i) s = sampleCascade(i, rel + N * frame.cascadeTexel[i] * offset);
    if (s < 0.0) return 1.0;
    --i;

    // Blend into the next cascade over the last 15% of this one, and fade out at the end of the last.
    float end = frame.cascadeSplits[i];
    float start = i == 0 ? 0.0 : frame.cascadeSplits[i - 1];
    float blend = smoothstep(end - (end - start) * 0.15, end, z);
    if (blend > 0.0) {
        float next = i < 3 ? sampleCascade(i + 1, rel + N * frame.cascadeTexel[i + 1] * offset) : 1.0;
        s = mix(s, next < 0.0 ? 1.0 : next, blend);
    }
    return s;
}
