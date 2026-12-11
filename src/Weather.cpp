#include "Weather.h"

#include "WorldMap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {

// Vulkan cube face order and orientation (as coverage.comp's cubeDir): texel (s, t) in [-1, 1] of face f.
glm::dvec3 cubeDir(int face, double s, double t) {
    switch (face) {
        case 0: return {1.0, -t, -s};
        case 1: return {-1.0, -t, s};
        case 2: return {s, 1.0, t};
        case 3: return {s, -1.0, -t};
        case 4: return {s, -t, 1.0};
        default: return {-s, -t, -1.0};
    }
}

uint8_t unorm8(double v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); }

}  // namespace

const char* Weather::overrideName(Override o) {
    switch (o) {
        case Override::None: return "Natural";
        case Override::Clear: return "Clear";
        case Override::Cloudy: return "Cloudy";
        case Override::Rain: return "Rain";
        case Override::Thunder: return "Thunderstorm";
        case Override::Snow: return "Snow";
        case Override::Fog: return "Fog";
        case Override::Downpour: return "Downpour";
        case Override::Blizzard: return "Blizzard";
        case Override::Hurricane: return "Hurricane";
        default: return "?";
    }
}

Weather::Weather() {
    if (const char* env = std::getenv("WORLDTHING_WEATHER")) {
        const struct { const char* name; Override mode; } modes[] = {
            {"clear", Override::Clear},       {"cloudy", Override::Cloudy}, {"rain", Override::Rain},
            {"storm", Override::Thunder},     {"thunder", Override::Thunder}, {"snow", Override::Snow},
            {"fog", Override::Fog},           {"downpour", Override::Downpour}, {"blizzard", Override::Blizzard},
            {"hurricane", Override::Hurricane}};
        for (const auto& m : modes)
            if (std::strcmp(env, m.name) == 0) override_ = m.mode;
    }
}

float Weather::rainCloudBase(float type, float rate) {
    // As clouds.glsl: profileBase over the shell, rain clouds hanging down to its base.
    constexpr float kBase = 1100.0f, kTop = 2600.0f, kFairBase01 = 0.2f;
    const float rain = std::clamp(rate * 2.0f, 0.0f, 1.0f);
    const float t = std::clamp((type - 0.1f) / 0.2f, 0.0f, 1.0f);
    const float s = t * t * (3.0f - 2.0f * t);
    const float base01 = (0.03f + (kFairBase01 - 0.03f) * s) * (1.0f - rain);
    return kBase + base01 * (kTop - kBase);
}

std::vector<uint8_t> Weather::buildClimateCube(const WorldMap& map) {
    constexpr int n = kClimateSize;
    std::vector<uint8_t> texels(size_t(6) * n * n * 4);
    for (int face = 0; face < 6; ++face)
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const double s = (x + 0.5) / n * 2.0 - 1.0, t = (y + 0.5) / n * 2.0 - 1.0;
                const WorldMap::Sample c = map.sample(glm::normalize(cubeDir(face, s, t)));
                uint8_t* p = &texels[((size_t(face) * n + y) * n + x) * 4];
                p[0] = unorm8(c.precip);
                p[1] = unorm8((c.temp0 + 45.0) / 90.0);
                p[2] = unorm8(c.macro / 800.0);
                p[3] = unorm8(0.5 + c.continent * 10.0);  // a soft coast
            }
    return texels;
}

void Weather::update(double dt, const WeatherProbe& probe) {
    if (probe.local.w < 0.0f) return;  // nothing read back yet
    if (!primed_) {
        local_ = probe.local;
        local2_ = probe.local2;
        primed_ = true;
        return;
    }
    // About 3 s to follow a change: walking into a shower feels gradual, not like a switch.
    const float k = static_cast<float>(1.0 - std::exp(-dt / 3.0));
    local_ += (probe.local - local_) * k;
    local2_ += (probe.local2 - local2_) * k;
}
