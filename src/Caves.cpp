#include "Caves.h"

#include "Hash.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int T = CaveTile::kSize;

// Worms stop this far (horizontally) from the centre of their region, so a tile only gathers regions within
// kReach + the widest radius: Minecraft's caves reach 8 chunks the same way.
constexpr double kReach = 120.0;
constexpr double kMaxRadius = 16.0;
// Ore veins and rock blobs stay within a few blocks of their region.
constexpr double kOreReach = 10.0;

constexpr size_t kTileCacheSize = 1536;
constexpr size_t kRegionCacheSize = 32768;

// Override precedence where features overlap: open space wins over ores, ores over blobs, fluids over air.
int rank(Block b) {
    switch (b) {
        case Block::Count: return 0;  // nothing
        case Block::Granite: case Block::Diorite: return 1;
        case Block::Air: return 3;
        case Block::Water: return 4;
        case Block::Lava: return 5;
        default: return 2;  // ores
    }
}

uint64_t regionKey(int face, int rx, int ry) {
    return (uint64_t(face) << 40) | (uint64_t(uint32_t(rx) & 0xfffff) << 20) | uint64_t(uint32_t(ry) & 0xfffff);
}
uint64_t tileKey(int face, int ti, int tj) { return regionKey(face, ti, tj); }

std::atomic<uint64_t> g_instances{0};

}  // namespace

// A carve primitive in its region's face coordinates (u, v = column coordinates, k = layer).
struct Caves::Prim {
    enum Kind : uint8_t { Tunnel, Ravine, Sphere };
    double u, v, k;
    float rh, rv;
    Kind kind;
    Block block;            // Sphere: the ore or rock it places
    int16_t lavaK, waterK;  // Tunnel/Ravine: carved layers below these fill with lava / water
    uint16_t table;         // Ravine: its width table (index into Region::tables)
};

struct Caves::Region {
    std::vector<Prim> carves;  // tunnels, rooms and ravines (reach kReach)
    std::vector<Prim> spheres;  // ore veins and rock blobs (reach kOreReach)
    std::vector<std::array<float, 128>> tables;
    // Horizontal bounds (u0, v0, u1, v1, including radii) and lowest reach of each list, in the region's face
    // coordinates: a tile skips a whole list it cannot touch.
    struct Box {
        double u0 = 1e30, v0 = 1e30, u1 = -1e30, v1 = -1e30, kLo = 1e30;
        void add(const Prim& p) {
            u0 = std::min(u0, p.u - p.rh), u1 = std::max(u1, p.u + p.rh);
            v0 = std::min(v0, p.v - p.rh), v1 = std::max(v1, p.v + p.rh);
            kLo = std::min(kLo, p.k - (p.kind == Prim::Ravine ? p.rv * 2.45 : p.rv));
        }
        bool misses(double i0, double j0, double size) const {
            return u1 < i0 || u0 > i0 + size || v1 < j0 || v0 > j0 + size;
        }
    } carveBox, sphereBox;
};

bool CaveColumn::anyOpen() const {
    for (const CaveRun* r = begin; r != end; ++r)
        if (isCarvedBlock(r->block)) return true;
    return false;
}

Caves::Caves(const Terrain& terrain, uint32_t seed, bool enabled)
    : terrain_(terrain), seed_(seed), enabled_(enabled), instance_(++g_instances) {}

Caves::~Caves() = default;

// ---- Region generation ----

namespace {

struct RegionBuilder {
    const Terrain& terrain;
    int face;
    double cu, cv;  // region centre
    std::vector<Caves::Prim>& carves;

    bool inReach(double u, double v) const { return std::hypot(u - cu, v - cv) <= kReach; }

    void push(double u, double v, double k, double rh, double rv, Caves::Prim::Kind kind, int lavaK, int waterK,
              uint16_t table = 0) {
        carves.push_back({u, v, k, static_cast<float>(rh), static_cast<float>(rv), kind, Block::Air,
                          static_cast<int16_t>(std::clamp(lavaK, -32000, 32000)),
                          static_cast<int16_t>(std::clamp(waterK, -32000, 32000)), table});
    }

    // Minecraft's cave node: a worm whose radius swells and shrinks along its length, wandering in yaw and
    // pitch, splitting once into two branches. start = -1 makes a room: one wide, flat ellipsoid.
    void tunnel(uint64_t seed, double u, double k, double v, double width, double yaw, double pitch, int start,
                int end, double heightScale, int lavaK, int waterK) {
        SplitMix rng(seed);
        double dYaw = 0.0, dPitch = 0.0;
        if (end <= 0) {
            const int range = 112;
            end = range - rng.nextInt(range / 4);
        }
        bool room = false;
        if (start == -1) {
            start = end / 2;
            room = true;
        }
        const int branchAt = rng.nextInt(end / 2) + end / 4;
        const bool steep = rng.nextInt(6) == 0;
        for (; start < end; ++start) {
            const double rh = std::min(1.5 + std::sin(start * kPi / end) * width, kMaxRadius);
            const double rv = rh * heightScale;
            const double cp = std::cos(pitch), sp = std::sin(pitch);
            u += std::cos(yaw) * cp;
            v += std::sin(yaw) * cp;
            k += sp;
            pitch *= steep ? 0.92 : 0.7;
            pitch += dPitch * 0.1;
            yaw += dYaw * 0.1;
            dPitch *= 0.9;
            dYaw *= 0.75;
            dPitch += (rng.nextDouble() - rng.nextDouble()) * rng.nextDouble() * 2.0;
            dYaw += (rng.nextDouble() - rng.nextDouble()) * rng.nextDouble() * 4.0;
            if (!inReach(u, v)) return;

            if (!room && start == branchAt && width > 1.0) {
                tunnel(rng.next(), u, k, v, rng.nextDouble() * 0.5 + 0.5, yaw - kPi / 2, pitch / 3.0, start, end, 1.0,
                       lavaK, waterK);
                tunnel(rng.next(), u, k, v, rng.nextDouble() * 0.5 + 0.5, yaw + kPi / 2, pitch / 3.0, start, end, 1.0,
                       lavaK, waterK);
                return;
            }
            if (room || rng.nextInt(4) != 0) {
                push(u, v, k, rh, rv, Caves::Prim::Tunnel, lavaK, waterK);
                if (room) return;
            }
        }
    }

    // Minecraft's ravine: a tall, narrow worm (vertical stretch 3) whose width varies by layer.
    void ravine(uint64_t seed, double u, double k, double v, double width, double yaw, double pitch, int lavaK,
                int waterK, uint16_t table) {
        SplitMix rng(seed);
        double dYaw = 0.0, dPitch = 0.0;
        const int end = 112 - rng.nextInt(28);
        for (int start = 0; start < end; ++start) {
            double rh = 1.5 + std::sin(start * kPi / end) * width;
            double rv = rh * 3.0;
            rh *= rng.nextDouble() * 0.25 + 0.75;
            rv *= rng.nextDouble() * 0.25 + 0.75;
            rh = std::min(rh, kMaxRadius);
            const double cp = std::cos(pitch), sp = std::sin(pitch);
            u += std::cos(yaw) * cp;
            v += std::sin(yaw) * cp;
            k += sp;
            pitch *= 0.7;
            pitch += dPitch * 0.05;
            yaw += dYaw * 0.05;
            dPitch *= 0.8;
            dYaw *= 0.5;
            dPitch += (rng.nextDouble() - rng.nextDouble()) * rng.nextDouble() * 2.0;
            dYaw += (rng.nextDouble() - rng.nextDouble()) * rng.nextDouble() * 4.0;
            if (!inReach(u, v)) return;
            if (rng.nextInt(4) == 0) continue;
            push(u, v, k, rh, rv, Caves::Prim::Ravine, lavaK, waterK, table);
        }
    }
};

int surfaceAt(const Terrain& terrain, int face, double u, double v) {
    return static_cast<int>(std::floor(terrain.height(planet::latticeDir(face, u, v))));
}

// Minecraft's ore vein: spheres along a short segment, their radius swelling towards the middle.
void vein(SplitMix& rng, std::vector<Caves::Prim>& out, Block block, int size, double u, double k, double v) {
    const double a = rng.nextDouble() * kPi;
    const double s = size / 8.0;
    const double u0 = u + std::sin(a) * s, u1 = u - std::sin(a) * s;
    const double v0 = v + std::cos(a) * s, v1 = v - std::cos(a) * s;
    const double k0 = k + rng.nextInt(3) - 2, k1 = k + rng.nextInt(3) - 2;
    for (int l = 0; l <= size; ++l) {
        const double t = static_cast<double>(l) / size;
        const double cu = u0 + (u1 - u0) * t, cv = v0 + (v1 - v0) * t, ck = k0 + (k1 - k0) * t;
        const double d = rng.nextDouble() * size / 16.0;
        const double r = ((std::sin(l * kPi / size) + 1.0) * d + 1.0) / 2.0;
        out.push_back({cu, cv, ck, static_cast<float>(r), static_cast<float>(r), Caves::Prim::Sphere, block, 0, 0, 0});
    }
}

}  // namespace

std::shared_ptr<const Caves::Region> Caves::buildRegion(int face, int rx, int ry) const {
    auto out = std::make_shared<Region>();
    if (!enabled_) return out;
    const uint64_t base = mix64((uint64_t(seed_) << 48) ^ (uint64_t(face) << 44) ^ (uint64_t(uint32_t(rx)) << 22) ^
                                uint64_t(uint32_t(ry)) ^ 0xca7eULL);
    const double cu = rx * kRegion + kRegion * 0.5, cv = ry * kRegion + kRegion * 0.5;

    // Caves: a little rarer than Minecraft's (1 region in 9 has any, against 1 chunk in 7).
    {
        SplitMix rng(base ^ 0x1111);
        int n = rng.nextInt(rng.nextInt(rng.nextInt(15) + 1) + 1);
        if (rng.nextInt(9) != 0) n = 0;
        RegionBuilder b{terrain_, face, cu, cv, out->carves};
        for (int c = 0; c < n; ++c) {
            const double u = rx * kRegion + rng.nextInt(kRegion) + 0.5, v = ry * kRegion + rng.nextInt(kRegion) + 0.5;
            const int h = surfaceAt(terrain_, face, u, v);
            // Mostly shallow systems (often breaking the surface); one in four starts deep and heads down.
            const bool deep = rng.nextInt(4) == 0;
            const int depth = deep ? 80 + rng.nextInt(160) : 6 + rng.nextInt(rng.nextInt(74) + 1);
            const double k = h - depth;
            const int lavaK = h - 160;  // deep systems end in lava lakes
            // One system in five is partly flooded: its lower parts hold water.
            const int waterK = rng.nextInt(5) == 0 ? static_cast<int>(k) + rng.nextInt(9) - 4 : INT16_MIN;
            int tunnels = 1;
            if (rng.nextInt(4) == 0) {
                b.tunnel(rng.next(), u, k, v, 1.0 + rng.nextDouble() * 6.0, 0.0, 0.0, -1, -1, 0.5, lavaK, waterK);
                tunnels += rng.nextInt(4);
            }
            for (int t = 0; t < tunnels; ++t) {
                const double yaw = rng.nextDouble() * kPi * 2.0;
                double pitch = (rng.nextDouble() - 0.5) * 2.0 / 8.0;
                if (deep) pitch = (rng.nextDouble() - 0.6) * 2.0 / 5.0;
                double width = rng.nextDouble() * 2.0 + rng.nextDouble();
                if (rng.nextInt(10) == 0) width *= rng.nextDouble() * rng.nextDouble() * 3.0 + 1.0;
                b.tunnel(rng.next(), u, k, v, width, yaw, pitch, 0, 0, 1.0, lavaK, waterK);
            }
        }
    }

    // Ravines: 1 region in 70 (Minecraft: 1 chunk in 50), starting near the surface so many are open to the sky.
    {
        SplitMix rng(base ^ 0x2222);
        if (rng.nextInt(70) == 0) {
            const double u = rx * kRegion + rng.nextInt(kRegion) + 0.5, v = ry * kRegion + rng.nextInt(kRegion) + 0.5;
            const int h = surfaceAt(terrain_, face, u, v);
            const double k = h - (rng.nextInt(rng.nextInt(40) + 8) + 6);
            const double yaw = rng.nextDouble() * kPi * 2.0;
            const double pitch = (rng.nextDouble() - 0.5) * 2.0 / 8.0;
            const double width = (rng.nextDouble() * 2.0 + rng.nextDouble()) * 2.0;
            std::array<float, 128> table{};
            float f = 1.0f;
            for (int y = 0; y < 128; ++y) {
                if (y == 0 || rng.nextInt(3) == 0) f = 1.0f + static_cast<float>(rng.nextDouble() * rng.nextDouble());
                table[y] = f * f;
            }
            out->tables.push_back(table);
            const int waterK = rng.nextInt(6) == 0 ? static_cast<int>(k) - 8 + rng.nextInt(6) : INT16_MIN;
            RegionBuilder b{terrain_, face, cu, cv, out->carves};
            b.ravine(rng.next(), u, k, v, width, yaw, pitch, h - 160, waterK,
                     static_cast<uint16_t>(out->tables.size() - 1));
        }
    }

    // Ores (Minecraft vein sizes and counts per chunk) and rock blobs, at depths below the local surface.
    {
        SplitMix rng(base ^ 0x3333);
        struct OreKind {
            Block block;
            int size, attempts;
            int minDepth, range;
            bool triangular;
        };
        constexpr OreKind kOres[] = {
            {Block::CoalOre, 17, 20, 0, 140, false},
            {Block::CopperOre, 10, 16, 0, 100, false},
            {Block::TinOre, 8, 12, 10, 110, false},
            {Block::IronOre, 9, 20, 20, 100, true},  // 20 + (0..99) + (0..99): most common mid-depth
            {Block::Granite, 33, 6, 6, 194, false},
            {Block::Diorite, 33, 4, 6, 194, false},
        };
        // Veins sit tens of blocks down, so the surface they are measured from is interpolated from a 3 x 3 grid
        // over the region (9 height lookups instead of one per attempt: those dominated region builds).
        constexpr int kStep = kRegion / 2;
        double grid[3][3];
        for (int gy = 0; gy < 3; ++gy)
            for (int gx = 0; gx < 3; ++gx)
                grid[gy][gx] = terrain_.height(planet::latticeDir(face, rx * kRegion + gx * kStep + 0.5,
                                                                  ry * kRegion + gy * kStep + 0.5));
        auto surface = [&](double u, double v) {
            const double fu = std::clamp((u - rx * kRegion) / kStep, 0.0, 1.999999);
            const double fv = std::clamp((v - ry * kRegion) / kStep, 0.0, 1.999999);
            const int x = static_cast<int>(fu), y = static_cast<int>(fv);
            const double tx = fu - x, ty = fv - y;
            const double top = grid[y][x] + (grid[y][x + 1] - grid[y][x]) * tx;
            const double bottom = grid[y + 1][x] + (grid[y + 1][x + 1] - grid[y + 1][x]) * tx;
            return static_cast<int>(std::floor(top + (bottom - top) * ty));
        };
        for (const OreKind& o : kOres)
            for (int a = 0; a < o.attempts; ++a) {
                const double u = rx * kRegion + rng.nextInt(kRegion), v = ry * kRegion + rng.nextInt(kRegion);
                const int depth = o.minDepth + (o.triangular ? rng.nextInt(o.range) + rng.nextInt(o.range)
                                                             : rng.nextInt(o.range));
                const int h = surface(u, v);
                vein(rng, out->spheres, o.block, o.size, u, h - depth, v);
            }
    }
    for (const Prim& p : out->carves) out->carveBox.add(p);
    for (const Prim& p : out->spheres) out->sphereBox.add(p);
    return out;
}

std::shared_ptr<const Caves::Region> Caves::region(int face, int rx, int ry) const {
    const uint64_t key = regionKey(face, rx, ry);
    {
        std::lock_guard lock(regionMutex_);
        if (auto it = regions_.find(key); it != regions_.end()) return it->second;
    }
    std::shared_ptr<const Region> r = buildRegion(face, rx, ry);
    std::lock_guard lock(regionMutex_);
    if (regions_.size() >= kRegionCacheSize) regions_.clear();
    return regions_.emplace(key, std::move(r)).first->second;
}

// ---- Tiles ----

std::shared_ptr<const CaveTile> Caves::buildTile(int face, int ti, int tj, TileDetail detail) const {
    const auto t0 = std::chrono::steady_clock::now();
    auto tile = std::make_shared<CaveTile>();
    tile->face = face;
    tile->ti = ti;
    tile->tj = tj;
    tile->detail = detail;
    const bool full = detail == TileDetail::Full;
    const int i0 = ti * T, j0 = tj * T;

    // Heights with a one-column border (wrapped past face edges), for the sea check below. A Full tile copies
    // them from the tile's Openings version when that was built first (coarse levels reach an area before
    // level 0 does).
    constexpr int P = T + 2;
    std::array<int, P * P> hp;
    const std::shared_ptr<const CaveTile> other =
        full ? findOrBuildTile(face, ti, tj, TileDetail::Openings, false) : nullptr;
    if (other) {
        hp = other->paddedHeights;
        tile->infos = other->infos;
    } else {
        for (int y = -1; y <= T; ++y)
            for (int x = -1; x <= T; ++x) {
                const planet::Column c = planet::wrapColumn(face, i0 + x, j0 + y);
                const glm::dvec3 dir = planet::latticeDir(c.face, c.i + 0.5, c.j + 0.5);
                if (x >= 0 && y >= 0 && x < T && y < T) {
                    const ColumnInfo info = terrain_.column(dir);
                    tile->infos[y * T + x] = info;
                    hp[(y + 1) * P + (x + 1)] = info.h;
                } else {
                    hp[(y + 1) * P + (x + 1)] = static_cast<int>(std::floor(terrain_.height(dir)));
                }
            }
    }
    if (!full) tile->paddedHeights = hp;
    int hMax = INT_MIN, hMin = INT_MAX;
    std::array<int, T * T> minNb;
    for (int y = 0; y < T; ++y)
        for (int x = 0; x < T; ++x) {
            const int h = hp[(y + 1) * P + (x + 1)];
            tile->heights[y * T + x] = h;
            hMax = std::max(hMax, h);
            hMin = std::min(hMin, h);
            int m = h;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) m = std::min(m, hp[(y + 1 + dy) * P + (x + 1 + dx)]);
            minNb[y * T + x] = m;
        }
    // The highest water surface (sea, river or lake) around each column, for the same check.
    std::array<int, T * T> maxWater;
    for (int y = 0; y < T; ++y)
        for (int x = 0; x < T; ++x) {
            int w = tile->infos[y * T + x].water;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if (x + dx >= 0 && y + dy >= 0 && x + dx < T && y + dy < T)
                        w = std::max(w, tile->infos[(y + dy) * T + x + dx].water);
            maxWater[y * T + x] = w;
        }

    if (!enabled_) {
        tile->runStart.fill(0);
        tilesBuilt_++;
        return tile;
    }

    // Every region whose features can reach the tile: region cells of the tile's (extended) face coordinates,
    // each wrapped onto the face that owns it. Sampled every half region, so cells past an edge (where the
    // lattice is slightly squeezed) cannot slip through.
    struct Gathered {
        std::shared_ptr<const Region> region;
        int face;
        bool near;  // within ore reach as well
    };
    std::vector<Gathered> gathered;
    {
        const int margin = static_cast<int>(kReach + kMaxRadius) + 1;
        const int nearMargin = static_cast<int>(kOreReach) + kRegion;
        const int step = kRegion / 2;
        if (i0 - margin >= 0 && j0 - margin >= 0 && i0 + T + margin < planet::kFaceSize &&
            j0 + T + margin < planet::kFaceSize) {
            // Nothing wraps: the sample grid below visits every region between its first and last, and a region
            // is near when a near sample falls into it along both axes.
            auto axis = [&](int lo0) {
                std::vector<std::pair<int, bool>> cells;  // (region index, near)
                for (int u = lo0 - margin; u <= lo0 + T + margin; u += step) {
                    const int r = u / kRegion;
                    const bool near = u >= lo0 - nearMargin && u <= lo0 + T + nearMargin;
                    if (cells.empty() || cells.back().first != r) cells.emplace_back(r, near);
                    else cells.back().second = cells.back().second || near;
                }
                return cells;
            };
            const auto us = axis(i0), vs = axis(j0);
            gathered.reserve(us.size() * vs.size());
            for (const auto& [ry, nearV] : vs)
                for (const auto& [rx, nearU] : us) gathered.push_back({region(face, rx, ry), face, nearU && nearV});
        } else {
            std::unordered_map<uint64_t, size_t> seen;
            for (int v = j0 - margin; v <= j0 + T + margin; v += step)
                for (int u = i0 - margin; u <= i0 + T + margin; u += step) {
                    const planet::Column c = planet::wrapColumn(face, u, v);
                    const int rx = c.i / kRegion, ry = c.j / kRegion;
                    const bool near = u >= i0 - nearMargin && u <= i0 + T + nearMargin && v >= j0 - nearMargin &&
                                      v <= j0 + T + nearMargin;
                    const auto [it, added] = seen.try_emplace(regionKey(c.face, rx, ry), gathered.size());
                    if (added) gathered.push_back({region(c.face, rx, ry), c.face, near});
                    else if (near) gathered[it->second].near = true;
                }
        }
    }
    // Primitives in tile coordinates, culled to the tile.
    struct Placed {
        double u, v, k;
        float rh, rv;
        float reachV;  // vertical extent
        const Prim* prim;
        const Region* region;
    };
    std::vector<Placed> placed;
    // Openings tiles cover only the layers near the surface, and need no ores or blobs (open space wins over them).
    const double kFloor = full ? -1e30 : static_cast<double>(hMin - kOpeningsDepth);
    auto place = [&](const Gathered& g, const Prim& p) {
        double u = p.u, v = p.v, k = p.k;
        if (g.face != face) {
            const planet::LatticePos lp = planet::projectToFace(face, planet::latticeToWorld(g.face, u, v, k));
            u = lp.u, v = lp.v, k = lp.k;
        }
        if (u + p.rh < i0 || u - p.rh > i0 + T || v + p.rh < j0 || v - p.rh > j0 + T) return;
        // Ravines reach sqrt(6) times their vertical radius (see the carve test below).
        const float reachV = p.kind == Prim::Ravine ? p.rv * 2.45f : p.rv;
        if (k - reachV > hMax || k + reachV < kFloor) return;
        placed.push_back({u, v, k, p.rh, p.rv, reachV, &p, g.region.get()});
    };
    for (const Gathered& g : gathered) {
        const Region& r = *g.region;
        const bool sameFace = g.face == face;  // boxes are in the region's face coordinates
        if (!r.carves.empty() && !(sameFace && (r.carveBox.misses(i0, j0, T) || r.carveBox.kLo > hMax)))
            for (const Prim& p : r.carves) place(g, p);
        if (full && g.near && !r.spheres.empty() && !(sameFace && (r.sphereBox.misses(i0, j0, T) || r.sphereBox.kLo > hMax)))
            for (const Prim& p : r.spheres) place(g, p);
    }

    if (placed.empty()) {
        tile->runStart.fill(0);
        tilesBuilt_++;
        buildNs_ += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        return tile;
    }

    int kLo = INT_MAX, kHi = INT_MIN;
    for (const Placed& p : placed) {
        kLo = std::min(kLo, static_cast<int>(std::floor(p.k - p.reachV)) - 1);
        kHi = std::max(kHi, static_cast<int>(std::ceil(p.k + p.reachV)) + 1);
    }
    kHi = std::min(kHi, hMax);
    kLo = std::max(kLo, -30000);
    if (!full) kLo = std::max(kLo, static_cast<int>(kFloor));
    if (kLo > kHi) {
        tile->runStart.fill(0);
        tilesBuilt_++;
        return tile;
    }
    const int layers = kHi - kLo + 1;
    thread_local std::vector<Block> dense;
    dense.assign(static_cast<size_t>(layers) * T * T, Block::Count);
    // Per column, the layers any primitive wrote (lo > hi: none): the passes below scan only those.
    std::array<int, T * T> colLo, colHi;
    colLo.fill(INT_MAX);
    colHi.fill(INT_MIN);
    auto at = [&](int x, int y, int k) -> Block& { return dense[(static_cast<size_t>(y) * T + x) * layers + (k - kLo)]; };

    for (const Placed& p : placed) {
        const Prim& prim = *p.prim;
        // Cells whose centre (n + 0.5) can lie inside: n in (c - r - 0.5, c + r - 0.5).
        const int xLo = std::max(0, static_cast<int>(std::floor(p.u - p.rh - 0.5)) - i0);
        const int xHi = std::min(T - 1, static_cast<int>(std::ceil(p.u + p.rh - 0.5)) - i0);
        const int yLo = std::max(0, static_cast<int>(std::floor(p.v - p.rh - 0.5)) - j0);
        const int yHi = std::min(T - 1, static_cast<int>(std::ceil(p.v + p.rh - 0.5)) - j0);
        const int zLo = std::max(kLo, static_cast<int>(std::floor(p.k - p.reachV - 0.5)));
        const int zHi = std::min(kHi, static_cast<int>(std::ceil(p.k + p.reachV - 0.5)));
        const float* table = prim.kind == Prim::Ravine ? p.region->tables[prim.table].data() : nullptr;
        for (int y = yLo; y <= yHi; ++y) {
            const double dv = (j0 + y + 0.5 - p.v) / p.rh;
            for (int x = xLo; x <= xHi; ++x) {
                const double du = (i0 + x + 0.5 - p.u) / p.rh;
                const double horiz = du * du + dv * dv;
                if (horiz >= 1.0 && prim.kind != Prim::Ravine) continue;
                const int n = y * T + x;
                const int h = tile->heights[n];
                const int m = minNb[n];
                const int top = std::min(zHi, h - 1);  // only the ground: above it is already open
                if (zLo <= top) {
                    colLo[n] = std::min(colLo[n], zLo);
                    colHi[n] = std::max(colHi[n], top);
                }
                for (int k = zLo; k <= top; ++k) {
                    const double dk = (k + 0.5 - p.k) / p.rv;
                    Block value;
                    if (prim.kind == Prim::Sphere) {
                        if (horiz + dk * dk >= 1.0) continue;
                        if (k >= h - Terrain::kSoilDepth) continue;  // ores and blobs only replace rock
                        value = prim.block;
                    } else {
                        if (prim.kind == Prim::Tunnel) {
                            if (dk <= -0.7 || horiz + dk * dk >= 1.0) continue;  // flat floors, as in Minecraft
                        } else {
                            if (horiz * table[k & 127] + dk * dk / 6.0 >= 1.0) continue;
                        }
                        // Never open up next to the sea: unsupported water would stand as a wall.
                        if (const int w = maxWater[n]; m <= w && k >= m - 4 && k <= w) continue;
                        value = k < prim.lavaK ? Block::Lava : k < prim.waterK ? Block::Water : Block::Air;
                        // Fluids stay below the lowest surrounding ground, so none faces the open air sideways.
                        if (value != Block::Air && k >= m - 1) value = Block::Air;
                    }
                    Block& cell = at(x, y, k);
                    if (rank(value) > rank(cell)) cell = value;
                }
            }
        }
    }

    // Where a cave opens up through grass, the dirt left as its floor grows grass again (as in Minecraft).
    for (int y = 0; y < T; ++y)
        for (int x = 0; x < T; ++x) {
            const int h = tile->heights[y * T + x];
            if (tile->infos[y * T + x].top != Block::Grass || h - 1 > colHi[y * T + x] || h - 1 < colLo[y * T + x] ||
                at(x, y, h - 1) != Block::Air)
                continue;
            int k = h - 1;
            while (k > kLo && at(x, y, k - 1) == Block::Air) --k;
            if (k - 1 >= h - Terrain::kSoilDepth && k - 1 >= kLo && at(x, y, k - 1) == Block::Count) {
                at(x, y, k - 1) = Block::Grass;
                colLo[y * T + x] = std::min(colLo[y * T + x], k - 1);
            }
        }

    // Runs, bottom-up. A fluid cell over a carved air cell (where systems with different levels overlap) drains.
    for (int y = 0; y < T; ++y)
        for (int x = 0; x < T; ++x) {
            tile->runStart[y * T + x] = static_cast<uint32_t>(tile->runs.size());
            Block below = Block::Count;
            for (int k = colLo[y * T + x], kEnd = colHi[y * T + x]; k <= kEnd; ++k) {
                Block& b = at(x, y, k);
                if ((b == Block::Water || b == Block::Lava) && below == Block::Air) b = Block::Air;
                below = b;
                if (b == Block::Count) continue;
                if (isCarvedBlock(b)) {
                    tile->openLo = std::min(tile->openLo, k);
                    tile->openHi = std::max(tile->openHi, k);
                    if (b == Block::Lava) tile->hasLava = true;
                }
                if (!tile->runs.empty() && tile->runs.size() > tile->runStart[y * T + x] &&
                    tile->runs.back().k1 == k && tile->runs.back().block == b)
                    tile->runs.back().k1 = static_cast<int16_t>(k + 1);
                else
                    tile->runs.push_back({static_cast<int16_t>(k), static_cast<int16_t>(k + 1), b});
            }
        }
    tile->runStart[T * T] = static_cast<uint32_t>(tile->runs.size());
    tile->runs.shrink_to_fit();

    tilesBuilt_++;
    buildNs_ += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    return tile;
}

// The cached tile of a detail level, building it if `build` (else null when not cached).
std::shared_ptr<const CaveTile> Caves::findOrBuildTile(int face, int ti, int tj, TileDetail detail, bool build) const {
    const uint64_t key = tileKey(face, ti, tj) | (detail == TileDetail::Openings ? 1ULL << 63 : 0);
    std::shared_future<std::shared_ptr<const CaveTile>> future;
    std::promise<std::shared_ptr<const CaveTile>> promise;
    bool building = false;
    TileShard& shard = tileShards_[(key * 0x9E3779B97F4A7C15ULL) >> 60];
    {
        std::lock_guard lock(shard.mutex);
        auto it = shard.tiles.find(key);
        if (it != shard.tiles.end()) {
            it->second.lastUse = ++shard.useClock;
            future = it->second.tile;
        } else {
            if (!build) return nullptr;
            constexpr size_t kShardCapacity = kTileCacheSize / kTileShards;
            if (shard.tiles.size() >= kShardCapacity) {
                // Drop the least recently used eighth (only finished tiles: pending ones have waiters).
                std::vector<std::pair<uint64_t, uint64_t>> ages;
                ages.reserve(shard.tiles.size());
                for (const auto& [k, e] : shard.tiles)
                    if (e.tile.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                        ages.emplace_back(e.lastUse, k);
                const size_t drop = std::min(ages.size(), kShardCapacity / 8);
                std::nth_element(ages.begin(), ages.begin() + static_cast<std::ptrdiff_t>(drop), ages.end());
                for (size_t n = 0; n < drop; ++n) shard.tiles.erase(ages[n].second);
            }
            future = promise.get_future().share();
            shard.tiles.emplace(key, TileEntry{future, ++shard.useClock});
            building = true;
        }
    }
    if (building) {
        try {
            promise.set_value(buildTile(face, ti, tj, detail));
        } catch (...) {
            promise.set_exception(std::current_exception());
        }
    }
    return future.get();
}

std::shared_ptr<const CaveTile> Caves::tile(int face, int ti, int tj, TileDetail detail) const {
    if (detail == TileDetail::Openings)
        if (auto full = findOrBuildTile(face, ti, tj, TileDetail::Full, false)) return full;
    return findOrBuildTile(face, ti, tj, detail, true);
}

namespace {

struct TlsEntry {
    uint64_t instance = 0;
    uint64_t key = 0;
    std::shared_ptr<const CaveTile> tile;
};
thread_local std::array<TlsEntry, 4> t_recent;
thread_local unsigned t_next = 0;

}  // namespace

const CaveTile& Caves::cachedTile(const planet::Column& c, TileDetail detail) const {
    const int ti = c.i / T, tj = c.j / T;
    const uint64_t key = tileKey(c.face, ti, tj);
    for (const TlsEntry& e : t_recent)
        if (e.instance == instance_ && e.key == key && e.tile &&
            (detail == TileDetail::Openings || e.tile->detail == TileDetail::Full))
            return *e.tile;
    TlsEntry& slot = t_recent[t_next++ % t_recent.size()];
    slot.instance = instance_;
    slot.key = key;
    slot.tile = tile(c.face, ti, tj, detail);
    return *slot.tile;
}

CaveColumn Caves::column(const planet::Column& c, std::shared_ptr<const CaveTile>& holder, TileDetail detail) const {
    const int ti = c.i / T, tj = c.j / T;
    if (!holder || holder->face != c.face || holder->ti != ti || holder->tj != tj ||
        (detail == TileDetail::Full && holder->detail != TileDetail::Full))
        holder = tile(c.face, ti, tj, detail);
    return holder->column(c.i - ti * T, c.j - tj * T);
}

std::optional<Block> Caves::at(const planet::Column& c, int k) const {
    const CaveTile& t = cachedTile(c, TileDetail::Full);
    return t.column(c.i % T, c.j % T).at(k);
}

bool Caves::carvedAt(const planet::Column& c, int k) const {
    const CaveTile& t = cachedTile(c, TileDetail::Openings);
    const std::optional<Block> b = t.column(c.i % T, c.j % T).at(k);
    return b && isCarvedBlock(*b);
}

int Caves::height(const planet::Column& c) const {
    return cachedTile(c, TileDetail::Openings).heights[(c.j % T) * T + (c.i % T)];
}

ColumnInfo Caves::info(const planet::Column& c) const {
    return cachedTile(c, TileDetail::Openings).infos[(c.j % T) * T + (c.i % T)];
}
