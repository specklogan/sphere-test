// 3D noise for the cloud textures, generated once at startup (coverage.comp, detail.comp).

vec3 hash33(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.xxy + p.yxx) * p.zyx);
}

// Gradient noise in about [-1, 1]. With period > 0 the lattice wraps every `period` cells.
float gradientNoise(vec3 p, float period) {
    vec3 i = floor(p), f = fract(p);
    vec3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n[8];
    for (int c = 0; c < 8; ++c) {
        vec3 o = vec3(c & 1, (c >> 1) & 1, (c >> 2) & 1);
        vec3 cell = i + o;
        if (period > 0.0) cell = mod(cell, period);
        vec3 g = normalize(hash33(cell + 0.5) * 2.0 - 1.0);
        n[c] = dot(g, f - o);
    }
    float x0 = mix(n[0], n[1], u.x), x1 = mix(n[2], n[3], u.x);
    float x2 = mix(n[4], n[5], u.x), x3 = mix(n[6], n[7], u.x);
    return mix(mix(x0, x1, u.y), mix(x2, x3, u.y), u.z) * 1.6;
}

float fbm(vec3 p, int octaves, float period) {
    float sum = 0.0, amp = 0.5, norm = 0.0;
    for (int o = 0; o < octaves; ++o) {
        sum += gradientNoise(p, period) * amp;
        norm += amp;
        p *= 2.0;
        period *= 2.0;
        amp *= 0.5;
    }
    return sum / norm;
}

// Distance to the nearest feature point, about [0, 1]. With period > 0 the cells wrap.
float worley(vec3 p, float period) {
    vec3 i = floor(p), f = fract(p);
    float best = 1.0;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                vec3 o = vec3(x, y, z);
                vec3 cell = i + o;
                if (period > 0.0) cell = mod(cell, period);
                vec3 d = o + hash33(cell + 0.37) - f;
                best = min(best, dot(d, d));
            }
    return sqrt(best);
}
