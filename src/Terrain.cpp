#include "Terrain.h"

#include "Caves.h"
#include "Hash.h"
#include "Rivers.h"
#include "WorldMap.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <numeric>
#include <random>

namespace {

double fade(double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }
double lerp(double a, double b, double t) { return a + (b - a) * t; }
double smoothstep(double e0, double e1, double x) {
    const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double grad(uint8_t hash, double x, double y, double z) {
    const int h = hash & 15;
    const double u = h < 8 ? x : y;
    const double v = h < 4 ? y : (h == 12 || h == 14 ? x : z);
    return ((h & 1) ? -u : u) + ((h & 2) ? -v : v);
}

// Temperature falls with height: degrees C per layer. The game's vertical scale is compressed (peaks of a few
// hundred blocks stand for mountains kilometres high), so this is several times Earth's 6.5 C per km.
constexpr double kLapse = WorldMap::kLapse;

}  // namespace

const char* biomeName(Biome b) {
    static constexpr const char* kNames[] = {
        "ocean",   "deep_ocean", "frozen_ocean", "river",  "beach",  "stony_shore", "ice_cap",
        "tundra",  "alpine",     "mountain",     "taiga",  "forest", "birch_forest", "plains",
        "steppe",  "swamp",      "jungle",       "savanna", "desert", "badlands",
    };
    static_assert(std::size(kNames) == static_cast<size_t>(Biome::Count));
    return kNames[static_cast<int>(b)];
}

glm::u8vec3 blockColor(Block b) {
    switch (b) {
        case Block::Stone: return {128, 128, 132};
        case Block::Dirt: return {121, 85, 58};
        case Block::Grass: return {92, 150, 60};
        case Block::Sand: return {219, 203, 148};
        case Block::Snow: return {240, 244, 250};
        case Block::Water: return {48, 92, 170};
        case Block::Planks: return {170, 130, 80};
        case Block::Torch: return {255, 190, 90};
        case Block::OakLog: return {104, 80, 50};
        case Block::OakLeaves: return {60, 110, 40};
        case Block::BirchLog: return {215, 212, 200};
        case Block::BirchLeaves: return {110, 150, 70};
        case Block::SpruceLog: return {70, 50, 32};
        case Block::SpruceLeaves: return {60, 95, 65};
        case Block::ShortGrass: case Block::Fern: case Block::TallGrassLower: case Block::TallGrassUpper:
        case Block::Bush:
            return {92, 150, 60};
        case Block::RedFlower: return {200, 40, 30};
        case Block::YellowFlower: return {240, 200, 40};
        case Block::BlueFlower: return {70, 110, 230};
        case Block::WhiteFlower: return {235, 235, 230};
        case Block::PurpleFlower: return {150, 90, 200};
        case Block::SunflowerLower: case Block::SunflowerUpper: return {240, 190, 30};
        case Block::DeadBush: return {130, 92, 50};
        case Block::DryGrass: return {196, 170, 96};
        case Block::ReedsLower: case Block::ReedsUpper: return {120, 140, 70};
        case Block::Seagrass: case Block::Kelp: case Block::KelpTop: return {70, 130, 40};
        case Block::Lava: return {230, 100, 20};
        case Block::Sandstone: return {214, 196, 146};
        case Block::Limestone: return {196, 190, 170};
        case Block::Shale: return {84, 84, 90};
        case Block::Conglomerate: return {150, 132, 112};
        case Block::Slate: return {78, 86, 98};
        case Block::Marble: return {226, 224, 218};
        case Block::Granite: return {168, 124, 110};
        case Block::Diorite: return {200, 200, 198};
        case Block::Basalt: return {48, 48, 52};
        case Block::Gabbro: return {64, 66, 64};
        case Block::CoalOre: return {100, 100, 104};
        case Block::IronOre: return {150, 130, 118};
        case Block::CopperOre: return {140, 120, 100};
        case Block::TinOre: return {150, 150, 158};
        case Block::RedSand: return {190, 102, 44};
        case Block::Gravel: return {132, 126, 122};
        case Block::Mud: return {62, 56, 52};
        case Block::Clay: return {160, 166, 178};
        case Block::Podzol: return {106, 74, 38};
        case Block::CoarseDirt: return {118, 86, 60};
        case Block::SnowyGrass: return {236, 242, 248};
        case Block::Ice: return {150, 186, 236};
        case Block::PackedIce: return {160, 190, 230};
        case Block::Terracotta: return {152, 94, 68};
        case Block::TerracottaOrange: return {162, 84, 38};
        case Block::TerracottaRed: return {143, 61, 47};
        case Block::TerracottaYellow: return {186, 133, 36};
        case Block::TerracottaWhite: return {210, 178, 161};
        case Block::TerracottaBrown: return {77, 51, 36};
        case Block::Cactus: return {88, 130, 50};
        case Block::JungleLog: return {86, 68, 40};
        case Block::JungleLeaves: return {48, 120, 30};
        case Block::AcaciaLog: return {104, 98, 90};
        case Block::AcaciaLeaves: return {100, 120, 40};
        default: return {255, 0, 255};
    }
}

namespace {
std::atomic<uint64_t> g_terrainInstances{0};
}  // namespace

Terrain::Terrain(uint32_t seed) : instance_(++g_terrainInstances), seed_(seed), trees_(!std::getenv("WORLDTHING_NO_TREES")),
      plants_(!std::getenv("WORLDTHING_NO_PLANTS")) {
    std::array<uint8_t, 256> p;
    std::iota(p.begin(), p.end(), 0);
    std::shuffle(p.begin(), p.end(), std::mt19937(seed));
    for (int i = 0; i < 512; ++i) perm_[i] = p[i & 255];
    map_ = std::make_unique<WorldMap>(*this, seed);
    // Debug: WORLDTHING_NO_RIVERS turns rivers and lakes off.
    rivers_ = std::make_unique<Rivers>(*this, *map_, seed, !std::getenv("WORLDTHING_NO_RIVERS"));
    // Debug: WORLDTHING_NO_CAVES turns caves, ravines and ores off (for A/B benchmarks).
    caves_ = std::make_unique<Caves>(*this, seed, !std::getenv("WORLDTHING_NO_CAVES"));
}

Terrain::~Terrain() = default;

double Terrain::noise(const glm::dvec3& p) const {
    const glm::dvec3 f = glm::floor(p);
    const int X = static_cast<int>(f.x) & 255, Y = static_cast<int>(f.y) & 255, Z = static_cast<int>(f.z) & 255;
    const double x = p.x - f.x, y = p.y - f.y, z = p.z - f.z;
    const double u = fade(x), v = fade(y), w = fade(z);

    const int A = perm_[X] + Y, AA = perm_[A] + Z, AB = perm_[A + 1] + Z;
    const int B = perm_[X + 1] + Y, BA = perm_[B] + Z, BB = perm_[B + 1] + Z;

    return lerp(lerp(lerp(grad(perm_[AA], x, y, z), grad(perm_[BA], x - 1, y, z), u),
                     lerp(grad(perm_[AB], x, y - 1, z), grad(perm_[BB], x - 1, y - 1, z), u), v),
                lerp(lerp(grad(perm_[AA + 1], x, y, z - 1), grad(perm_[BA + 1], x - 1, y, z - 1), u),
                     lerp(grad(perm_[AB + 1], x, y - 1, z - 1), grad(perm_[BB + 1], x - 1, y - 1, z - 1), u), v),
                w);
}

double Terrain::fbm(glm::dvec3 p, int octaves) const {
    double sum = 0.0, amp = 1.0, norm = 0.0;
    for (int o = 0; o < octaves; ++o) {
        sum += noise(p) * amp;
        norm += amp;
        amp *= 0.5;
        p = p * 2.03 + glm::dvec3(17.1, -3.7, 9.3);
    }
    return sum / norm;
}

double Terrain::ridged(glm::dvec3 p, int octaves) const {
    // Sharp crests where the noise crosses zero; each octave weighted by the one before, so the detail gathers
    // on the ridges and the valleys stay smooth.
    double sum = 0.0, amp = 1.0, norm = 0.0, weight = 1.0;
    for (int o = 0; o < octaves; ++o) {
        double n = 1.0 - std::abs(noise(p));
        n *= n;
        sum += n * amp * weight;
        norm += amp;
        weight = std::clamp(n * 1.6, 0.0, 1.0);
        amp *= 0.5;
        p = p * 2.03 + glm::dvec3(-5.3, 11.9, 2.1);
    }
    return sum / norm;
}

double Terrain::beltNoise(const glm::dvec3& p) const {
    const glm::dvec3 q = p / 34000.0;
    const glm::dvec3 warp(noise(q * 1.7 + glm::dvec3(12.0, 3.0, -8.0)), noise(q * 1.7 + glm::dvec3(-4.0, 19.0, 6.0)),
                          noise(q * 1.7 + glm::dvec3(9.0, -14.0, 21.0)));
    return fbm(q + warp * 0.5 + glm::dvec3(-77.0, 31.0, 5.0), 3);
}

double Terrain::plateauNoise(const glm::dvec3& p) const {
    return fbm(p / 14000.0 + glm::dvec3(55.0, -23.0, 71.0), 2);
}

glm::dvec3 Terrain::climateDir(const glm::dvec3& dir) const {
    const glm::dvec3 p = dir * planet::kRadius;
    const glm::dvec3 w(noise(p / 2200.0 + glm::dvec3(3.0, 71.0, -9.0)), noise(p / 2200.0 + glm::dvec3(-42.0, 5.0, 17.0)),
                       noise(p / 2200.0 + glm::dvec3(28.0, -33.0, 60.0)));
    return glm::normalize(p + w * 900.0);
}

Terrain::Shape Terrain::shape(const glm::dvec3& dir) const {
    const glm::dvec3 p = dir * planet::kRadius;  // sample on the sea-level sphere, in blocks
    const WorldMap::Sample S = map_->sample(dir);
    const WorldMap::Sample& C = S;  // the climate fields are sampled at warped points already
    Shape out{};
    const double s = S.continent;
    out.continent = s;
    out.temp0 = C.temp0;
    out.precip = C.precip;
    out.mesa = C.mesa;

    double h = WorldMap::baseElevation(s);
    const double belt = WorldMap::beltMask(S.belt, s);
    out.belt = belt;
    if (belt > 0.002) h += WorldMap::kMountainHeight * belt * ridged(p / 2600.0 + glm::dvec3(-77.0, 4.0, 19.0), 5);
    h += WorldMap::plateauHeight(S.plateau, s);
    // Hills: rolling everywhere on land, rugged in hill country and the foothills of the belts.
    const double land = smoothstep(-0.05, 0.3, s);
    const double hillAmp = 5.0 + land * (8.0 + 55.0 * smoothstep(0.05, 0.6, S.hilly)) + 50.0 * belt;
    h += fbm(p / 700.0 + glm::dvec3(31.4), 4) * hillAmp;
    h += fbm(p / 170.0 + glm::dvec3(-8.0, 2.0, 44.0), 3) * (1.5 + 5.0 * land);
    h = WorldMap::compressPeaks(h);

    // Biome shaping, with continuous weights so borders never form cliffs.
    out.desert = smoothstep(16.0, 21.0, C.temp0) * smoothstep(0.22, 0.13, C.precip) * land;
    out.badlands = out.desert * smoothstep(0.0, 0.15, C.mesa);
    out.swamp = smoothstep(0.6, 0.74, C.precip) * smoothstep(5.0, 10.0, C.temp0) * smoothstep(20.0, 6.0, h) *
                smoothstep(0.0, 0.15, s);
    if (out.desert > 0.0 && out.badlands < 1.0) {
        // Dunes: long sharp-crested ridges, plus smaller ones across them.
        const glm::dvec3 q = p / 110.0 + glm::dvec3(noise(p / 400.0 + glm::dvec3(5.0)), 0.0, 0.0) * 1.5;
        const double crest = 1.0 - std::abs(noise(q + glm::dvec3(0.0, 13.0, -2.0)));
        h += (out.desert - out.badlands) * (crest * crest * crest * 10.0 + noise(p / 37.0 + glm::dvec3(9.0)) * 2.0);
    }
    if (out.badlands > 0.0) {
        // Mesas: flat-topped buttes and terraced slopes.
        // Mesas: flat-topped buttes standing over terraced slopes.
        const double butte = smoothstep(0.02, 0.10, fbm(p / 380.0 + glm::dvec3(-3.0, 66.0, 12.0), 3)) * 46.0;
        constexpr double kStep = 6.0;
        const double t = (h + butte) / kStep;
        const double terraced = kStep * (std::floor(t) + smoothstep(0.55, 0.95, t - std::floor(t)));
        h = lerp(h, terraced, out.badlands);
    }
    // Swamps: flats just above the water, with pools.
    if (out.swamp > 0.0) h = lerp(h, 0.5 + fbm(p / 60.0 + glm::dvec3(21.0, -7.0, 3.0), 2) * 4.5, out.swamp);

    h += fbm(p / 48.0 + glm::dvec3(5.5), 2) * 2.5 * (1.0 - 0.6 * out.swamp);

    out.water = planet::kSeaLevel;
    out.river = false;
    // (Null while the rivers are being built: they read the heights without themselves.)
    if (rivers_ && rivers_->enabled()) {
        if (const std::optional<Rivers::Hit> r = rivers_->query(dir)) {
            const double bank = std::floor(r->level) + 1.0;
            if (r->lake) {
                // Lakes: a bowl inside the outline (mask > 0.5), deepest in the middle; around it the shore is
                // eased down (or up) towards the water and kept just above it, so the lake is always held in.
                if (r->mask > 0.5) {
                    h = std::min(h, r->level - 1.0 - 10.0 * smoothstep(0.5, 0.95, r->mask));
                    out.water = static_cast<int>(std::floor(r->level));
                    out.river = true;
                } else {
                    // The shore slopes all the way down to the bank at the water's edge.
                    const double t = smoothstep(0.12, 0.5, r->mask);
                    h = lerp(h, bank, t * t);
                    if (r->mask > 0.4) h = std::max(h, bank);
                }
            } else {
                // Rivers. The channel: cut down below the water. The valley around it: graded towards the banks
                // (just above the water), from above and below, fully where the ground is low, so lowland rivers
                // get floodplains and highland ones gorges. Next to the channel the banks are kept at least as
                // high as the water, so it never stands as a wall.
                const double valley = r->width * Rivers::kValleyScale + Rivers::kValleyBase;
                if (r->dist < r->width) {
                    const double edge = std::clamp(1.0 - r->dist / r->width, 0.0, 1.0);
                    const double bed = r->level - 1.0 - r->depth * std::sqrt(edge);
                    h = std::min(h, bed);
                    out.water = static_cast<int>(std::floor(r->level));
                    out.river = true;
                } else {
                    const double t = std::clamp((r->dist - r->width) / valley, 0.0, 1.0);
                    const double relief = std::max(h - bank, 0.0);
                    const double ease = (1.0 - smoothstep(0.0, 1.0, t)) * (relief < 50.0 ? 1.0 : 50.0 / relief);
                    h = lerp(h, bank + (h - bank) * 0.15, ease);
                    if (r->dist < r->width + 3.0) h = std::max(h, bank);
                }
            }
        }
    }
    out.h = h;
    return out;
}

double Terrain::height(const glm::dvec3& dir) const { return shape(dir).h; }

ColumnInfo Terrain::pickColumn(const glm::dvec3& dir, const Shape& sh) const {
    ColumnInfo c;
    c.h = static_cast<int>(std::floor(sh.h));
    c.water = std::max(sh.water, planet::kSeaLevel);
    const glm::dvec3 p = dir * planet::kRadius;
    const double T = sh.temp0 - kLapse * std::max(sh.h, 0.0);
    c.celsius = static_cast<float>(T);
    const double P = sh.precip;
    const double patch = noise(p / 40.0 + glm::dvec3(-13.0, 7.0, 101.0));
    auto set = [&](Biome b, Block top, Block soil) {
        c.biome = b;
        c.top = top;
        c.soil = soil;
    };

    if (c.h < c.water) {
        // Under water: the sea floor, or the bed of a river, lake or swamp pool.
        if (sh.river || (sh.continent > 0.05 && sh.swamp < 0.5)) {
            const Block bed = patch > 0.35 ? Block::Clay : patch < -0.3 ? Block::Gravel : Block::Sand;
            set(Biome::River, bed, bed == Block::Clay ? Block::Clay : Block::Sand);
            c.ice = sh.temp0 - kLapse * std::max<double>(c.water, 0.0) < -5.0;
        } else if (sh.swamp >= 0.5) {
            set(Biome::Swamp, Block::Mud, Block::Mud);
        } else if (sh.temp0 + noise(p / 3000.0 + glm::dvec3(4.0, -61.0, 33.0)) * 5.0 + patch * 0.8 < -4.0) {
            // Sea ice: a ragged edge, with leads and floes along it.
            set(Biome::FrozenOcean, Block::Gravel, Block::Gravel);
            c.ice = true;
        } else if (c.h < -110) {
            const Block floor = patch > 0.2 ? Block::Clay : Block::Gravel;
            set(Biome::DeepOcean, floor, floor);
        } else {
            Block floor = Block::Gravel;
            if (sh.temp0 > 8.0) floor = (c.h > -30 || patch < 0.0) ? Block::Sand : Block::Clay;
            else if (patch > 0.4) floor = Block::Sand;
            set(Biome::Ocean, floor, floor == Block::Clay ? Block::Clay : floor);
        }
        return c;
    }

    // Shores: low ground near the sea.
    if (c.h <= planet::kSeaLevel + 1 + (patch > 0.3) && sh.continent < 0.3 && sh.swamp < 0.4 && !sh.river) {
        if (sh.belt > 0.3) set(Biome::StonyShore, patch > 0.2 ? Block::Gravel : Block::Stone, Block::Stone);
        else if (T < 0.0) set(Biome::Beach, Block::Gravel, Block::Gravel);
        else set(Biome::Beach, Block::Sand, Block::Sand);
        return c;
    }

    if (T < -12.0) {
        set(Biome::IceCap, Block::Snow, Block::PackedIce);
    } else if (T < -4.0) {
        if (c.h > 180) set(Biome::Alpine, Block::Snow, Block::Snow);
        else if (T < -7.5 || patch < -0.2) set(Biome::Tundra, Block::SnowyGrass, Block::Dirt);
        else set(Biome::Tundra, patch > 0.3 ? Block::CoarseDirt : Block::Grass, Block::Dirt);
    } else if (c.h > 290 + static_cast<int>(patch * 40.0) && T < 7.0) {
        // Above the tree line: bare rock and scree with patches of alpine meadow.
        if (patch > 0.25) set(Biome::Mountain, Block::Grass, Block::Dirt);
        else if (patch < -0.35) set(Biome::Mountain, Block::Gravel, Block::Gravel);
        else set(Biome::Mountain, Block::Stone, Block::Stone);
    } else if (sh.desert > 0.5) {
        // Badlands: red sand on the flats, bare banded terracotta on the mesa tops.
        if (sh.badlands > 0.5) set(Biome::Badlands, patch > -0.05 ? terracottaBand(c.h - 1) : Block::RedSand, Block::Terracotta);
        else set(Biome::Desert, Block::Sand, Block::Sand);
    } else if (T < 4.0) {
        if (P > 0.2) set(Biome::Taiga, patch > 0.15 ? Block::Podzol : Block::Grass, Block::Dirt);
        else set(Biome::Tundra, patch > 0.3 ? Block::CoarseDirt : Block::Grass, Block::Dirt);
    } else if (sh.swamp >= 0.5) {
        set(Biome::Swamp, patch > 0.35 ? Block::Mud : Block::Grass, Block::Dirt);
    } else if (T >= 18.0) {
        if (P < 0.42) set(Biome::Savanna, patch > 0.4 ? Block::CoarseDirt : Block::Grass, Block::Dirt);
        else if (P >= 0.64) set(Biome::Jungle, patch > 0.55 ? Block::Podzol : Block::Grass, Block::Dirt);
        else set(Biome::Forest, Block::Grass, Block::Dirt);
    } else {
        if (P < 0.12 && T > 10.0) set(Biome::Desert, Block::Sand, Block::Sand);  // cold desert
        else if (P < 0.22) set(Biome::Steppe, patch > 0.25 ? Block::CoarseDirt : Block::Grass, Block::Dirt);
        else if (P < 0.38) set(Biome::Plains, Block::Grass, Block::Dirt);
        else if (T < 11.0 && noise(p / 1500.0 + glm::dvec3(7.0, 88.0, -3.0)) > 0.1)
            set(Biome::BirchForest, Block::Grass, Block::Dirt);
        else set(Biome::Forest, Block::Grass, Block::Dirt);
    }
    // River and lake water above sea level freezes in the cold.
    if (sh.river && T < -5.0) c.ice = true;
    return c;
}

ColumnInfo Terrain::column(const glm::dvec3& dir) const { return pickColumn(dir, shape(dir)); }

ColumnInfo Terrain::columnInfo(const planet::Column& c) const { return caves_->info(c); }

Terrain::Climate Terrain::climate(const glm::dvec3& dir, double h) const {
    const WorldMap::Sample C = map_->sample(dir);
    const double T = C.temp0 - kLapse * std::max(h, 0.0);
    const double continent = C.continent;
    Climate out;
    out.celsius = T;
    out.temperature = std::clamp((T + 6.0) / 30.0, 0.0, 1.0);
    out.humidity = std::clamp(static_cast<double>(C.precip), 0.0, 1.0);
    out.swamp = smoothstep(0.6, 0.74, C.precip) * smoothstep(5.0, 10.0, C.temp0) * smoothstep(20.0, 6.0, h) *
                smoothstep(0.0, 0.15, continent);
    return out;
}

glm::u8vec3 Terrain::grassTint(const glm::dvec3& dir, double h) const {
    const Climate cl = climate(dir, h);
    const double temperature = cl.temperature, humidity = cl.humidity;

    // Triangular colormap, as in Minecraft: cold climates hold less moisture, so humidity only matters in
    // proportion to the warmth. Barycentric weights of the cold, dry and wet corners.
    const double wet = humidity * temperature;
    const double dry = temperature - wet;
    const double cold = 1.0 - temperature;
    constexpr glm::dvec3 kCold{128, 180, 151}, kDry{191, 183, 85}, kWet{71, 205, 51}, kSwamp{106, 112, 57};
    glm::dvec3 c = kCold * cold + kDry * dry + kWet * wet;
    c = glm::mix(c, kSwamp, smoothstep(0.25, 0.6, cl.swamp));
    return glm::u8vec3(glm::clamp(glm::round(c), 0.0, 255.0));
}

int Terrain::columnHeight(int face, int i, int j) const {
    // Cached in the cave tiles (which are needed for any lookup underground anyway).
    if (i >= 0 && j >= 0 && i < planet::kFaceSize && j < planet::kFaceSize) return caves_->height({face, i, j});
    return static_cast<int>(std::floor(height(planet::latticeDir(face, i + 0.5, j + 0.5))));
}

Block Terrain::terracottaBand(int k) {
    // Bands one to three layers thick, in the same order everywhere (the strata of one old basin).
    const uint64_t hsh = mix64(uint64_t(uint32_t(planet::floorDiv(k, 2))) * 0x9e3779b97f4a7c15ULL ^ 0x7e44aULL);
    const double r = unitHash(hsh);
    if (r < 0.30) return Block::Terracotta;
    if (r < 0.52) return Block::TerracottaOrange;
    if (r < 0.66) return Block::TerracottaRed;
    if (r < 0.78) return Block::TerracottaYellow;
    if (r < 0.90) return Block::TerracottaWhite;
    return Block::TerracottaBrown;
}

Block Terrain::generatedBlock(const ColumnInfo& c, int k) {
    if (k >= c.h) {
        if (k >= c.water) return Block::Air;
        return c.ice && k == c.water - 1 ? Block::Ice : Block::Water;
    }
    if (k == c.h - 1) return c.top;
    if (k >= c.h - kSoilDepth) return c.biome == Biome::Badlands ? terracottaBand(k) : c.soil;
    return Block::Stone;
}

// ---- Rock strata ----
//
// Sedimentary rock near the surface, in bands of absolute layer (shifted per column by a slow warp) so the
// layers run roughly level and hillsides and cliffs cut across them; metamorphic rock further down; dark
// igneous rock at depth, around the lava. Granite and diorite come as blobs (see Caves). Badlands show banded
// terracotta in their cliffs instead of the sedimentary rock.

Strata Terrain::strata(const planet::Column& c, const ColumnInfo& info) const {
    const glm::dvec3 p = planet::latticeDir(c.face, c.i + 0.5, c.j + 0.5) * planet::kRadius;
    const double warp = noise(p / 260.0 + glm::dvec3(13.0, -41.0, 7.5)) * 10.0 + noise(p / 70.0 + glm::dvec3(-3.0, 9.0, 61.0)) * 3.0;
    const double province = noise(p / 1800.0 + glm::dvec3(101.0, 7.0, -33.0));
    const double deep = noise(p / 600.0 + glm::dvec3(-17.0, 55.0, 2.0));
    Strata s;
    s.offset = static_cast<int>(std::lround(warp));
    s.province = std::clamp(static_cast<int>((province + 0.6) * 3.4), 0, 3);
    s.metaDepth = 45 + static_cast<int>(deep * 15.0);
    s.igneousDepth = 140 + static_cast<int>(deep * 25.0);
    s.sandy = info.top == Block::Sand || info.soil == Block::Sand;
    s.badlands = info.biome == Biome::Badlands;
    return s;
}

Block Terrain::stoneAt(const Strata& s, int h, int k) const {
    const int depth = h - 1 - k;
    if (s.badlands && depth < 70) return terracottaBand(k);
    if (s.sandy && depth < kSoilDepth + 4) return Block::Sandstone;
    const int kk = k + s.offset;
    auto bandHash = [&](int band, uint64_t salt) {
        return mix64((uint64_t(seed_) << 40) ^ (uint64_t(uint32_t(band)) * 0x9e3779b97f4a7c15ULL) ^ salt);
    };
    if (depth >= s.igneousDepth) {
        const double r = unitHash(bandHash(planet::floorDiv(kk, 11), 0x16e0));
        return r < 0.7 ? Block::Basalt : Block::Gabbro;
    }
    if (depth >= s.metaDepth) {
        const double r = unitHash(bandHash(planet::floorDiv(kk, 6), 0x3e7a));
        return r < 0.22 ? Block::Slate : r < 0.34 ? Block::Marble : Block::Stone;
    }
    // Bands of 4 layers; most repeat the band below, so beds come in varied thicknesses.
    int band = planet::floorDiv(kk, 4);
    uint64_t hsh = 0;
    for (int n = 0; n < 5; ++n, --band) {
        hsh = bandHash(band, 0x5ed1);
        if (unitHash(hsh) >= 0.5) break;
    }
    const double r = unitHash(hsh >> 16);
    // Cumulative weights of Stone, Sandstone, Limestone, Shale, Conglomerate per province.
    static constexpr double kWeights[4][5] = {
        {0.35, 0.42, 0.77, 0.97, 1.0},  // limestone basin
        {0.30, 0.70, 0.75, 0.90, 1.0},  // sandstone
        {0.35, 0.50, 0.60, 0.95, 1.0},  // shale
        {0.55, 0.65, 0.80, 0.90, 1.0},  // mostly plain stone
    };
    static constexpr Block kRocks[5] = {Block::Stone, Block::Sandstone, Block::Limestone, Block::Shale,
                                        Block::Conglomerate};
    for (int n = 0; n < 5; ++n)
        if (r < kWeights[s.province][n]) return kRocks[n];
    return Block::Stone;
}

bool Terrain::groundCarved(const planet::Column& c, int h) const {
    return caves_->carvedAt(c, h - 1);
}

Block Terrain::blockAt(int face, int i, int j, int k) const {
    const planet::Column c = planet::wrapColumn(face, i, j);
    return blockAt(c, 0, k);
}

Block Terrain::blockAt(const planet::Column& c, int /*h*/, int k) const {
    {
        std::shared_lock lock(editMutex_);
        if (const ColumnEdits* e = editsFor(c))
            for (const auto& [layer, b] : *e)
                if (layer == k) return b;
    }
    const ColumnInfo info = columnInfo(c);
    const int h = info.h;
    if (k < h) {
        if (const std::optional<Block> o = caves_->at(c, k)) return *o;
        const Block b = generatedBlock(info, k);
        return b == Block::Stone && k < h - kSoilDepth ? stoneAt(strata(c, info), h, k) : b;
    }
    const Block b = generatedBlock(info, k);
    if (b == Block::Air) {
        if (const Block t = treeBlockAt(c, k); t != Block::Air) return t;
        if (k >= h + kMaxLandPlant) return Block::Air;
        const PlantStack p = plants(c, info);
        if (k < p.k0 || k >= p.k0 + p.count) return Block::Air;
        // A two-block plant needs both cells clear of trees (the mesher applies the same rule).
        if (p.count == 2 && treeBlockAt(c, k == p.k0 ? k + 1 : k - 1) != Block::Air) return Block::Air;
        return p.blocks[k - p.k0];
    }
    if (b == Block::Water && k < h + kMaxPlantStack) {
        const PlantStack p = plants(c, info);
        if (k >= p.k0 && k < p.k0 + p.count) return p.blocks[k - p.k0];
    }
    return b;
}

const Terrain::ColumnEdits* Terrain::editsFor(const planet::Column& c) const {
    const auto it = edits_.find(planet::columnKey(c));
    return it == edits_.end() ? nullptr : &it->second;
}

void Terrain::setBlock(int face, int i, int j, int k, Block b) {
    const planet::Column c = planet::wrapColumn(face, i, j);
    std::unique_lock lock(editMutex_);
    if (b == Block::Torch) torches_.insert({c.face, c.i, c.j, k});
    else torches_.erase({c.face, c.i, c.j, k});
    ColumnEdits& e = edits_[planet::columnKey(c)];
    for (auto& [layer, existing] : e) {
        if (layer == k) {
            existing = b;
            return;
        }
    }
    e.emplace_back(k, b);
}

std::vector<std::pair<uint64_t, Terrain::ColumnEdits>> Terrain::exportEdits() const {
    std::shared_lock lock(editMutex_);
    return {edits_.begin(), edits_.end()};
}

void Terrain::importEdits(std::vector<std::pair<uint64_t, ColumnEdits>> edits) {
    std::unique_lock lock(editMutex_);
    edits_.clear();
    torches_.clear();
    for (auto& [key, list] : edits) {
        const planet::Column c = planet::columnFromKey(key);
        for (const auto& [k, b] : list)
            if (b == Block::Torch) torches_.insert({c.face, c.i, c.j, k});
        edits_[key] = std::move(list);
    }
}

std::vector<Terrain::TorchCell> Terrain::torches() const {
    std::shared_lock lock(editMutex_);
    return {torches_.begin(), torches_.end()};
}

// ---- Trees ----

namespace {

constexpr double kMaxTreeDensity = 0.6;  // trees per grid cell in the densest forest

// Trees per grid cell in each biome's woods.
double biomeTreeDensity(Biome b) {
    switch (b) {
        case Biome::Jungle: return 0.6;
        case Biome::Forest: return 0.5;
        case Biome::BirchForest: return 0.5;
        case Biome::Taiga: return 0.45;
        case Biome::Swamp: return 0.14;
        case Biome::Savanna: return 0.04;
        case Biome::Mountain: return 0.03;
        case Biome::Plains: return 0.025;
        case Biome::Tundra: return 0.012;
        case Biome::Steppe: return 0.006;
        default: return 0.0;
    }
}

bool treeGround(Block top) {
    return top == Block::Grass || top == Block::Podzol || top == Block::CoarseDirt || top == Block::SnowyGrass;
}

}  // namespace

double Terrain::forestDensity(const glm::dvec3& dir, Biome biome) const {
    const double base = biomeTreeDensity(biome);
    if (base <= 0.0) return 0.0;
    const glm::dvec3 p = dir * planet::kRadius;
    const double f = fbm(p / 900.0 + glm::dvec3(-55.0, 12.5, 301.0), 2);
    // Woods with clearings in the forest biomes; elsewhere scattered trees, gathered into groves.
    return base * (0.2 + 0.8 * smoothstep(-0.25, 0.25, f));
}

double Terrain::forestCover(const glm::dvec3& dir, Biome biome) const {
    if (!trees_) return 0.0;
    // A canopy covers 21 of a grid cell's 25 columns; overlaps and bare trunks bring that down a little.
    return std::min(1.0, forestDensity(dir, biome) * 0.8);
}

Block Terrain::canopyLeaves(Biome biome) {
    switch (biome) {
        case Biome::Taiga: case Biome::Tundra: case Biome::Mountain: return Block::SpruceLeaves;
        case Biome::BirchForest: return Block::BirchLeaves;
        case Biome::Jungle: return Block::JungleLeaves;
        case Biome::Savanna: return Block::AcaciaLeaves;
        default: return Block::OakLeaves;
    }
}

namespace {

// Per-thread direct-mapped cache of tree grid cells. A cell's tree depends only on the seed and the generated
// terrain (never on edits), so entries stay valid for the Terrain's lifetime. blockAt checks 25 columns' trees
// for every air cell, and each candidate otherwise costs a full column evaluation (the noise stack).
struct TreeCellEntry {
    uint64_t instance = 0;
    uint64_t key = ~0ULL;
    std::optional<std::pair<planet::Column, Tree>> tree;
};
thread_local std::array<TreeCellEntry, 2048> t_treeCells;

}  // namespace

std::optional<std::pair<planet::Column, Tree>> Terrain::treeInCell(int face, int gx, int gy, bool checkCaves) const {
    if (!trees_ || gx < 0 || gy < 0) return std::nullopt;
    const uint64_t key = (uint64_t(face) << 56) | (uint64_t(checkCaves) << 55) | (uint64_t(uint32_t(gx)) << 27) |
                         uint64_t(uint32_t(gy));
    TreeCellEntry& e = t_treeCells[mix64(key) & (t_treeCells.size() - 1)];
    if (e.instance != instance_ || e.key != key) {
        e.tree = computeTreeInCell(face, gx, gy, checkCaves);
        e.instance = instance_;
        e.key = key;
    }
    return e.tree;
}

std::optional<std::pair<planet::Column, Tree>> Terrain::computeTreeInCell(int face, int gx, int gy,
                                                                          bool checkCaves) const {
    const uint64_t hash = mix64((uint64_t(seed_) << 48) ^ (uint64_t(face) << 40) ^ (uint64_t(uint32_t(gx)) << 20) ^
                                uint64_t(uint32_t(gy)) ^ 0x3ee5ULL);
    const int i = gx * kTreeGrid + static_cast<int>(hash % 3), j = gy * kTreeGrid + static_cast<int>((hash >> 2) % 3);
    if (i >= planet::kFaceSize || j >= planet::kFaceSize) return std::nullopt;
    const double roll = static_cast<double>((hash >> 8) & 0xffff) / 65536.0;
    if (roll >= kMaxTreeDensity) return std::nullopt;
    const glm::dvec3 dir = planet::latticeDir(face, i + 0.5, j + 0.5);
    // With caves on, the column's cave tile is needed below anyway and caches exactly this ColumnInfo.
    const ColumnInfo info = checkCaves ? caves_->info({face, i, j}) : column(dir);
    if (info.h < info.water || !treeGround(info.top)) return std::nullopt;
    if (roll >= forestDensity(dir, info.biome)) return std::nullopt;
    if (checkCaves && groundCarved({face, i, j}, info.h)) return std::nullopt;

    const double pick = static_cast<double>((hash >> 24) & 0xffff) / 65536.0;
    const int size = static_cast<int>((hash >> 40) % 3);
    TreeKind kind = TreeKind::Oak;
    switch (info.biome) {
        case Biome::Taiga: case Biome::Tundra: case Biome::Mountain: case Biome::Alpine: kind = TreeKind::Spruce; break;
        case Biome::BirchForest: kind = pick < 0.8 ? TreeKind::Birch : TreeKind::Oak; break;
        case Biome::Jungle: kind = pick < 0.75 ? TreeKind::Jungle : TreeKind::Oak; break;
        case Biome::Savanna: kind = pick < 0.85 ? TreeKind::Acacia : TreeKind::Oak; break;
        case Biome::Forest:
            // Spruce mixed in towards the cold, jungle trees towards the tropics, birch in between.
            if (info.celsius < 6.0 + 6.0 * pick) kind = TreeKind::Spruce;
            else if (info.celsius > 18.0 && pick < 0.35) kind = TreeKind::Jungle;
            else if (info.celsius < 16.0 && pick > 0.7) kind = TreeKind::Birch;
            break;
        default: break;
    }
    int trunk = 4 + size;
    switch (kind) {
        case TreeKind::Spruce: trunk = 6 + static_cast<int>((hash >> 40) % 4); break;
        case TreeKind::Birch: trunk = 5 + size; break;
        case TreeKind::Jungle: trunk = 8 + size; break;
        case TreeKind::Acacia: trunk = 5 + size % 2; break;
        default: break;
    }
    return std::pair{planet::Column{face, i, j}, Tree{kind, info.h, trunk}};
}

std::optional<Tree> Terrain::treeAt(const planet::Column& c) const {
    const auto t = treeInCell(c.face, c.i / kTreeGrid, c.j / kTreeGrid);
    if (!t || t->first.i != c.i || t->first.j != c.j) return std::nullopt;
    return t->second;
}

Block Terrain::treeBlock(const Tree& t, int dx, int dy, int dk) {
    const int ax = std::abs(dx), ay = std::abs(dy);
    if (dk < 0 || ax > kTreeRadius || ay > kTreeRadius) return Block::Air;
    const bool center = ax == 0 && ay == 0;
    const int T = t.trunk;

    switch (t.kind) {
        case TreeKind::Spruce: {
            if (center && dk < T) return Block::SpruceLog;
            if (dk == T + 1) return center ? Block::SpruceLeaves : Block::Air;
            if (dk == T) return ax + ay <= 1 ? Block::SpruceLeaves : Block::Air;
            if (dk < 2 || dk > T) return Block::Air;
            // Rings below the tip, counted down from the top: narrow, wide, narrow, ... widening further down.
            const int u = T - 1 - dk;
            const bool wide = (u % 2 == 1) && u >= 2;
            const bool leaf = wide ? !(ax == 2 && ay == 2) : (u == 0 ? ax + ay <= 1 : ax <= 1 && ay <= 1);
            return leaf ? Block::SpruceLeaves : Block::Air;
        }
        case TreeKind::Jungle: {
            // A tall bare trunk with tufts part way up and a broad crown.
            if (center && dk < T) return Block::JungleLog;
            if (dk == T - 2 || dk == T - 1) return (ax == 2 && ay == 2) ? Block::Air : Block::JungleLeaves;
            if (dk == T) return (ax <= 1 && ay <= 1) ? Block::JungleLeaves : Block::Air;
            if (dk == T - 5) return ax + ay == 1 ? Block::JungleLeaves : Block::Air;
            return Block::Air;
        }
        case TreeKind::Acacia: {
            // A thin trunk under a flat umbrella.
            if (center && dk < T) return Block::AcaciaLog;
            if (dk == T) return (ax == 2 && ay == 2) ? Block::Air : Block::AcaciaLeaves;
            if (dk == T + 1) return (ax <= 1 && ay <= 1) ? Block::AcaciaLeaves : Block::Air;
            return Block::Air;
        }
        default: break;
    }

    const Block log = t.kind == TreeKind::Birch ? Block::BirchLog : Block::OakLog;
    const Block leaves = t.kind == TreeKind::Birch ? Block::BirchLeaves : Block::OakLeaves;
    if (center && dk < T) return log;
    if (dk == T - 3 || dk == T - 2) return (ax == 2 && ay == 2) ? Block::Air : leaves;
    if (dk == T - 1) return (ax <= 1 && ay <= 1) ? leaves : Block::Air;
    if (dk == T) return ax + ay <= 1 ? leaves : Block::Air;
    return Block::Air;
}

Block Terrain::treeBlockAt(const planet::Column& c, int k) const {
    Block found = Block::Air;
    for (int dy = -kTreeRadius; dy <= kTreeRadius; ++dy)
        for (int dx = -kTreeRadius; dx <= kTreeRadius; ++dx) {
            const planet::Column n = planet::wrapColumn(c.face, c.i + dx, c.j + dy);
            const std::optional<Tree> t = treeAt(n);
            if (!t) continue;
            const Block b = treeBlock(*t, -dx, -dy, k - t->baseK);
            if (b == Block::Air) continue;
            if (!isTreeLeaves(b)) return b;  // a trunk wins over another tree's canopy
            found = b;
        }
    return found;
}

// ---- Plants ----

namespace {

double unit(uint64_t bits) { return unitHash(bits); }

}  // namespace

glm::vec2 Terrain::plantOffset(const planet::Column& c) const {
    const uint64_t hash = columnHash(seed_, c, 7);
    return {static_cast<float>(unit(hash) - 0.5) * 0.4f, static_cast<float>(unit(hash >> 16) - 0.5) * 0.4f};
}

PlantStack Terrain::plants(const planet::Column& c, const ColumnInfo& info) const {
    PlantStack out;
    const int h = info.h;
    out.k0 = h;
    if (!plants_) return out;
    if (groundCarved(c, h)) return out;
    const uint64_t hash = columnHash(seed_, c, 3);
    const double r = unit(hash), r2 = unit(hash >> 16), r3 = unit(hash >> 32);
    auto put = [&](Block b) { out.blocks[out.count++] = b; };
    auto tall = [&](Block lower, Block upper) {
        put(lower);
        put(upper);
    };
    const glm::dvec3 p = planet::latticeDir(c.face, c.i + 0.5, c.j + 0.5) * planet::kRadius;

    if (h < info.water) {
        // The sea or a lake bed: meadows of seagrass, and kelp forests in deeper, cool-to-temperate sea. Kelp
        // stops at least a block under the surface, so the top water cell (the one with the waves, or the ice)
        // is always plain water.
        if (h >= info.water - 1 || info.ice) return out;
        const int depth = info.water - h;
        if (info.biome == Biome::DeepOcean || info.biome == Biome::FrozenOcean) return out;
        const double kelpPatch = noise(p / 45.0 + glm::dvec3(71.0, -13.0, 5.5));
        if (info.biome == Biome::Ocean && depth >= 4 && kelpPatch > 0.05 && r < 0.5) {
            const int len = std::min(2 + static_cast<int>(r2 * 13.0), std::min(depth - 2, kMaxPlantStack));
            for (int n = 0; n < len - 1; ++n) put(Block::Kelp);
            put(Block::KelpTop);
        } else if (r < 0.45 + 0.3 * noise(p / 30.0 + glm::dvec3(-3.0, 88.0, 41.0))) {
            put(Block::Seagrass);
        }
        return out;
    }

    auto cactus = [&] {
        const int n = 1 + static_cast<int>(r2 * 3.0);
        for (int k = 0; k < n; ++k) put(Block::Cactus);
    };

    switch (info.top) {
        case Block::Sand:
            if (info.biome == Biome::Desert) {
                if (r < 0.003) cactus();
                else if (r < 0.018) put(Block::DeadBush);
            } else if (h > info.water && r < 0.025) {
                put(Block::DeadBush);  // dry beaches
            }
            return out;
        case Block::RedSand:
            if (r < 0.002) cactus();
            else if (r < 0.025) put(Block::DeadBush);
            return out;
        case Block::Grass: case Block::Podzol: case Block::CoarseDirt: case Block::SnowyGrass: case Block::Mud: break;
        default: return out;
    }

    const double patch = noise(p / 36.0 + glm::dvec3(12.0, 140.0, -61.0));
    const double meadow = noise(p / 150.0 + glm::dvec3(-90.0, 3.3, 27.0));
    // Mostly one colour per flower patch, with some of the others mixed in.
    auto flower = [&](std::initializer_list<Block> colours) {
        const int n = static_cast<int>(colours.size());
        int colour = std::clamp(static_cast<int>((noise(p / 90.0 + glm::dvec3(5.0, -77.0, 19.0)) + 0.6) * 0.85 * n), 0, n - 1);
        if (r3 < 0.25) colour = static_cast<int>(r3 * 20.0) % n;
        put(colours.begin()[colour]);
    };

    switch (info.biome) {
        case Biome::Tundra:
            if (info.top == Block::SnowyGrass) {
                if (r < 0.01) put(Block::DeadBush);
            } else if (r < 0.22) {
                put(Block::ShortGrass);
            } else if (r < 0.24) {
                put(Block::DeadBush);
            }
            return out;
        case Biome::Taiga:
            if (r < 0.3) put(Block::Fern);
            else if (r < 0.5) put(Block::ShortGrass);
            else if (r < 0.53) tall(Block::TallGrassLower, Block::TallGrassUpper);
            else if (r < 0.545) flower({Block::BlueFlower, Block::WhiteFlower});
            return out;
        case Biome::Jungle:
            if (r < 0.28) put(Block::Fern);
            else if (r < 0.46) put(Block::Bush);
            else if (r < 0.6) tall(Block::TallGrassLower, Block::TallGrassUpper);
            else if (r < 0.75) put(Block::ShortGrass);
            else if (r < 0.78) flower({Block::RedFlower, Block::YellowFlower, Block::PurpleFlower});
            return out;
        case Biome::Savanna:
            if (r < 0.32) put(Block::DryGrass);
            else if (r < 0.44) tall(Block::TallGrassLower, Block::TallGrassUpper);
            else if (r < 0.55) put(Block::ShortGrass);
            else if (r < 0.56) put(Block::DeadBush);
            return out;
        case Biome::Steppe:
            if (r < 0.3) put(Block::DryGrass);
            else if (r < 0.55) put(Block::ShortGrass);
            else if (r < 0.58) flower({Block::YellowFlower, Block::PurpleFlower, Block::WhiteFlower});
            else if (r < 0.59) put(Block::DeadBush);
            return out;
        case Biome::Swamp:
            if (info.top == Block::Mud) {
                if (r < 0.15 && h <= info.water + 2) tall(Block::ReedsLower, Block::ReedsUpper);
                return out;
            }
            if (r < 0.12 && h <= info.water + 2) tall(Block::ReedsLower, Block::ReedsUpper);
            else if (r < 0.42) put(Block::ShortGrass);
            else if (r < 0.52) put(Block::Fern);
            else if (r < 0.57) put(Block::Bush);
            else if (r < 0.59) put(Block::BlueFlower);
            return out;
        case Biome::Mountain:
            if (r < 0.3) put(Block::ShortGrass);
            else if (r < 0.34) flower({Block::WhiteFlower, Block::BlueFlower, Block::PurpleFlower});
            return out;
        default: break;
    }

    // Forests and plains: flower patches a few dozen blocks across, grassiness varying over a few hundred.
    const double flowerChance = patch > 0.22 ? (info.biome == Biome::Plains ? 0.25 : 0.2) : 0.015;
    const double grassChance = std::clamp(0.5 + 0.4 * meadow, 0.2, 0.85);
    if (r < flowerChance) {
        if (info.biome == Biome::Plains && info.celsius > 12.0 && patch > 0.3 && r2 < 0.3) {
            tall(Block::SunflowerLower, Block::SunflowerUpper);
            return out;
        }
        flower({Block::RedFlower, Block::YellowFlower, Block::BlueFlower, Block::WhiteFlower, Block::PurpleFlower});
    } else if (r < flowerChance + grassChance) {
        if (info.celsius < 9.0 && r2 < 0.45) put(Block::Fern);
        else if (r2 < 0.09 + 0.08 * meadow) tall(Block::TallGrassLower, Block::TallGrassUpper);
        else if (info.biome != Biome::Plains && r2 > 0.93) put(Block::Bush);
        else put(Block::ShortGrass);
    }
    return out;
}
