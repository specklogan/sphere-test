#include "Lightning.h"

#include "Atmosphere.h"
#include "Planet.h"
#include "Renderer.h"
#include "Terrain.h"
#include "Weather.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double kStrikesPerCell = 0.012;  // per second, per storm cell at full potential
constexpr double kCellSize = 2500.0;       // blocks (weather.comp STORM_CELL)
constexpr double kGroundShare = 0.35;      // the rest are flashes inside the cloud
constexpr size_t kMaxStrikes = 6;
constexpr double kStrokeDecay = 0.045;     // seconds
const glm::vec3 kFlashColor{0.78f, 0.84f, 1.0f};  // LIGHTNING_COLOR
constexpr float kAmbientScale = 0.3f;      // scene light at the flash, against the flash's own brightness
constexpr double kAmbientReach = 2500.0;   // blocks: the flash's light on the scene falls off beyond this

}  // namespace

Lightning::Lightning(uint32_t seed) : rng_(0xA0761D6478BD642Full ^ (uint64_t(seed) * 0xE7037ED1A0B428DBull)) {}

double Lightning::random() {
    uint64_t z = (rng_ += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return double(z >> 11) * (1.0 / 9007199254740992.0);
}

float Lightning::Strike::intensity() const {
    double sum = 0.0;
    for (int k = 0; k < strokeCount; ++k)
        if (age >= strokes[k]) sum += std::exp(-(age - strokes[k]) / kStrokeDecay);
    return static_cast<float>(std::min(sum, 1.5)) * strength;
}

// A jagged channel from a to b: midpoint displacement, depth levels deep (2^depth segments).
void Lightning::channel(const glm::dvec3& a, const glm::dvec3& b, int depth, float width, float brightness,
                        std::vector<Segment>& out) {
    if (depth == 0) {
        out.push_back({a, b, width, brightness});
        return;
    }
    const glm::dvec3 d = b - a;
    const double len = glm::length(d);
    // A random direction across the segment.
    glm::dvec3 r(random() - 0.5, random() - 0.5, random() - 0.5);
    r -= d * (glm::dot(r, d) / std::max(len * len, 1e-9));
    const double rl = glm::length(r);
    const glm::dvec3 mid = (a + b) * 0.5 + (rl > 1e-9 ? r / rl : glm::dvec3(0.0)) * (len * (0.08 + 0.14 * random()));
    channel(a, mid, depth - 1, width, brightness, out);
    channel(mid, b, depth - 1, width, brightness, out);
}

void Lightning::strikeAt(const glm::dvec3& dir, const Terrain& terrain, bool ground) { spawn(dir, terrain, ground); }

void Lightning::spawn(const glm::dvec3& dir, const Terrain& terrain, bool ground) {
    Strike s;
    s.strokeCount = 1 + static_cast<int>(random() * 3.99);
    double t = 0.0;
    for (int k = 0; k < s.strokeCount; ++k) {
        s.strokes[k] = t;
        t += 0.04 + 0.09 * random();
    }
    s.life = s.strokes[s.strokeCount - 1] + 0.4;
    const glm::dvec3 up = glm::normalize(dir);
    const double R = planet::kRadius;
    if (!ground) {
        // Inside the cloud: only the glow.
        s.flash = up * (R + 1500.0 + 900.0 * random());
        s.strength = static_cast<float>(0.5 + 0.4 * random());
    } else {
        const planet::LatticePos lp = planet::worldToLattice(up * R);
        const int ground = std::max(terrain.columnHeight(lp.face, static_cast<int>(std::floor(lp.u)),
                                                         static_cast<int>(std::floor(lp.v))),
                                    planet::kSeaLevel);
        const glm::dvec3 bottom = up * (R + ground + 0.5);
        // From inside the cloud, starting off to one side.
        glm::dvec3 side = glm::cross(up, std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0));
        side = glm::normalize(side);
        const glm::dvec3 side2 = glm::cross(up, side);
        const double a = random() * 6.2831853;
        const glm::dvec3 top =
            up * (R + atmosphere::kCloudBase + 150.0 + 400.0 * random()) + (side * std::cos(a) + side2 * std::sin(a)) * (150.0 + 250.0 * random());
        channel(top, bottom, 5, 1.0f, 1.0f, s.segments);
        // Branches off the upper part of the channel, reaching down and out and fading away.
        const int branches = 1 + static_cast<int>(random() * 2.99);
        for (int i = 0; i < branches && !s.segments.empty(); ++i) {
            const glm::dvec3 from = s.segments[static_cast<size_t>(random() * 0.6 * s.segments.size())].b;
            const double len = glm::length(top - bottom) * (0.15 + 0.25 * random());
            const double b = random() * 6.2831853;
            const glm::dvec3 out = glm::normalize(-up * (0.6 + 0.6 * random()) + (side * std::cos(b) + side2 * std::sin(b)));
            channel(from, from + out * len, 3, 0.5f, 0.45f, s.segments);
        }
        s.flash = (top + bottom) * 0.5;
        s.strength = 1.0f;
    }
    strikes_.push_back(std::move(s));
}

void Lightning::update(double dt, const WeatherProbe& probe, const glm::dvec3& cameraPos, const Terrain& terrain) {
    dt = std::clamp(dt, 0.0, 0.25);
    for (Strike& s : strikes_) s.age += dt;
    strikes_.erase(std::remove_if(strikes_.begin(), strikes_.end(), [](const Strike& s) { return s.age >= s.life; }),
                   strikes_.end());
    if (probe.local.w < 0.0f) return;  // no reading yet
    const glm::dvec3 up = glm::normalize(cameraPos);
    glm::dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 e2 = glm::cross(up, e1);
    for (const glm::vec4& cell : probe.storm) {
        const double p = cell.w;
        if (p <= 0.02 || strikes_.size() >= kMaxStrikes) continue;
        if (random() >= kStrikesPerCell * p * p * dt) continue;
        // Somewhere in the cell.
        const glm::dvec3 centre = glm::normalize(glm::dvec3(cell));
        const glm::dvec3 offset = (e1 * (random() - 0.5) + e2 * (random() - 0.5)) * kCellSize;
        spawn(glm::normalize(centre * planet::kRadius + offset), terrain, random() < kGroundShare);
    }
}

void Lightning::fill(FrameUniforms& u, const glm::dvec3& cameraPos) const {
    float brightest = 0.0f;
    glm::vec3 ambient(0.0f);
    int n = 0;
    for (const Strike& s : strikes_) {
        const float flash = s.intensity();
        if (flash <= 0.002f) continue;
        const glm::dvec3 rel = s.flash - cameraPos;
        if (flash > brightest) {
            brightest = flash;
            u.lightning = glm::vec4(glm::vec3(rel), flash);
        }
        const double d = glm::length(rel) / kAmbientReach;
        ambient += kFlashColor * (flash * kAmbientScale / static_cast<float>(1.0 + d * d));
        for (const Segment& seg : s.segments) {
            if (n >= kMaxBoltSegments) break;
            u.bolts[2 * n] = glm::vec4(glm::vec3(seg.a - cameraPos), seg.width);
            u.bolts[2 * n + 1] = glm::vec4(glm::vec3(seg.b - cameraPos), seg.brightness * flash);
            ++n;
        }
    }
    if (brightest <= 0.0f) u.lightning = glm::vec4(0.0f);
    u.lightningAmbient = glm::vec4(ambient, 0.0f);
    u.weatherExtra.w = static_cast<float>(n);
}
