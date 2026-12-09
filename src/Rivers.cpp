#include "Rivers.h"

#include "Hash.h"
#include "Terrain.h"
#include "WorldMap.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <queue>
#include <thread>

namespace {

constexpr int G = WorldMap::kGrid;
constexpr double kCell = WorldMap::kCell;
constexpr int kCells = 6 * G * G;

constexpr float kRiverFlow = 9.0f;   // runoff (cells of full rain) a cell must collect to carry a river
constexpr float kLakeDepth = 8.0f;   // blocks a depression must be filled by to hold a lake
constexpr uint8_t kDry = 0, kRiver = 1, kLake = 2, kSea = 3;

template <typename Fn>
void parallelFor(int count, Fn fn) {
    const unsigned threads = std::max(1u, std::min(std::thread::hardware_concurrency(), 32u));
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            for (int n; (n = next.fetch_add(1)) < count;) fn(n);
        });
    for (std::thread& t : pool) t.join();
}

}  // namespace

Rivers::Rivers(const Terrain& terrain, const WorldMap& map, uint32_t seed, bool enabled)
    : terrain_(terrain), map_(map), seed_(seed), enabled_(enabled) {
    if (enabled_) build();
}

Rivers::~Rivers() = default;

int Rivers::cellIndex(int face, int x, int y) const { return (face * G + y) * G + x; }

int Rivers::cellAt(int face, double u, double v) const {
    const int x = static_cast<int>(std::floor(u / kCell)), y = static_cast<int>(std::floor(v / kCell));
    return wrapCell(face, x, y);
}

int Rivers::wrapCell(int face, int x, int y) const {
    if (x >= 0 && y >= 0 && x < G && y < G) return cellIndex(face, x, y);
    const planet::LatticePos lp = planet::worldToLattice(planet::latticeDir(face, (x + 0.5) * kCell, (y + 0.5) * kCell));
    const int wx = std::clamp(static_cast<int>(std::floor(lp.u / kCell)), 0, G - 1);
    const int wy = std::clamp(static_cast<int>(std::floor(lp.v / kCell)), 0, G - 1);
    return cellIndex(lp.face, wx, wy);
}

glm::dvec3 Rivers::jitteredPoint(int cell) const {
    const int face = cell / (G * G), y = (cell / G) % G, x = cell % G;
    const uint64_t h = mix64((uint64_t(seed_) << 32) ^ uint64_t(cell) * 0x9e3779b97f4a7c15ULL ^ 0x51feULL);
    const double jx = (unitHash(h) - 0.5) * 0.6, jy = (unitHash(h >> 16) - 0.5) * 0.6;
    return planet::latticeDir(face, (x + 0.5 + jx) * kCell, (y + 0.5 + jy) * kCell);
}

void Rivers::build() {
    const auto t0 = std::chrono::steady_clock::now();

    // Cell centres: macro elevation, runoff, and the 8 neighbours (wrapped across face edges).
    std::vector<float> macro(kCells), runoff(kCells);
    std::vector<std::array<int32_t, 8>> nb(kCells);
    parallelFor(6 * G, [&](int row) {
        const int face = row / G, y = row % G;
        for (int x = 0; x < G; ++x) {
            const int c = cellIndex(face, x, y);
            const WorldMap::Sample s = map_.sample(face, (x + 0.5) * kCell, (y + 0.5) * kCell);
            // A little noise on the flats, so water does not run along the grid where the ground is level.
            const uint64_t h = mix64((uint64_t(seed_) << 32) ^ uint64_t(c) * 0x2545f4914f6cdd1dULL ^ 0x6a7cULL);
            macro[c] = s.macro + static_cast<float>(unitHash(h) - 0.5) * 3.0f;
            // Rain that is not lost to evaporation; little runs off frozen ground.
            runoff[c] = std::max(0.0f, s.precip - 0.1f) * (s.temp0 < -8.0f ? 0.3f : 1.0f);
            int n = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if (dx || dy) nb[c][n++] = wrapCell(face, x + dx, y + dy);
        }
    });

    // Priority flood from the sea: every land cell gets a filled level at least its own elevation and just above
    // the cell it was reached from, so water can always run downhill to the sea.
    std::vector<float> filled(macro);
    std::vector<int32_t> parent(kCells, -1);
    std::vector<uint8_t> visited(kCells, 0);
    kind_.assign(kCells, kDry);
    using Entry = std::pair<float, int32_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
    for (int c = 0; c < kCells; ++c)
        if (macro[c] < 0.0f) {
            kind_[c] = kSea;
            visited[c] = 1;
            open.emplace(macro[c], c);
        }
    while (!open.empty()) {
        const auto [v, c] = open.top();
        open.pop();
        for (int32_t n : nb[c]) {
            if (visited[n]) continue;
            visited[n] = 1;
            filled[n] = std::max(macro[n], v + 1e-3f);
            parent[n] = c;
            open.emplace(filled[n], n);
        }
    }

    // Flow: to the lowest neighbour on the filled surface (its flood parent at worst, which is always lower).
    down_.assign(kCells, -1);
    for (int c = 0; c < kCells; ++c) {
        if (kind_[c] == kSea) continue;
        int32_t best = parent[c];
        for (int32_t n : nb[c])
            if (filled[n] < filled[best]) best = n;
        down_[c] = best;
    }
    std::vector<int32_t> order;  // land cells, upstream first
    order.reserve(kCells);
    for (int c = 0; c < kCells; ++c)
        if (kind_[c] != kSea) order.push_back(c);
    std::sort(order.begin(), order.end(), [&](int32_t a, int32_t b) { return filled[a] > filled[b]; });
    std::vector<float> flow(kCells, 0.0f);
    for (int32_t c : order) {
        flow[c] += runoff[c];
        if (kind_[down_[c]] != kSea) flow[down_[c]] += flow[c];
    }

    for (int32_t c : order) {
        // A depression holds a lake only where enough water reaches it to make up for evaporation (dry basins
        // stay dry, like salt flats); deep ones need more.
        if (filled[c] - macro[c] > kLakeDepth && flow[c] >= kRiverFlow * (0.5f + (filled[c] - macro[c]) / 40.0f))
            kind_[c] = kLake;
        else if (flow[c] >= kRiverFlow) kind_[c] = kRiver;
    }
    // Lakes too small to matter (a lone filled cell) drain as rivers, or not at all.
    for (int32_t c : order) {
        if (kind_[c] != kLake) continue;
        int lakeNb = 0;
        for (int32_t n : nb[c]) lakeNb += kind_[n] == kLake;
        if (lakeNb == 0) kind_[c] = flow[c] >= kRiverFlow ? kRiver : kDry;
    }
    // A lake's outlet carries its water on to the sea.
    for (int32_t c : order)
        if (kind_[c] == kLake)
            for (int32_t d = down_[c]; d >= 0 && kind_[d] == kDry; d = down_[d]) kind_[d] = kRiver;

    // Upstream lists of wet cells (CSR).
    std::vector<uint32_t> upStart(kCells + 1, 0);
    std::vector<int32_t> up;
    for (int c = 0; c < kCells; ++c)
        if ((kind_[c] == kRiver || kind_[c] == kLake) && down_[c] >= 0) ++upStart[down_[c] + 1];
    for (int c = 0; c < kCells; ++c) upStart[c + 1] += upStart[c];
    up.resize(upStart[kCells]);
    {
        std::vector<uint32_t> fill(upStart.begin(), upStart.end() - 1);
        for (int c = 0; c < kCells; ++c)
            if ((kind_[c] == kRiver || kind_[c] == kLake) && down_[c] >= 0) up[fill[down_[c]]++] = c;
    }

    // Points, and the ground under each river point (the height without rivers: they are not built yet).
    point_.assign(kCells, glm::dvec3(0.0));
    std::vector<int32_t> wet;
    for (int c = 0; c < kCells; ++c)
        if (kind_[c] == kRiver || kind_[c] == kLake) wet.push_back(c);
    std::vector<float> ground(kCells, 0.0f);
    parallelFor(static_cast<int>(wet.size()), [&](int n) {
        const int c = wet[n];
        point_[c] = jitteredPoint(c);
        if (kind_[c] == kRiver) ground[c] = static_cast<float>(terrain_.shape(point_[c]).h);
    });
    for (int32_t c : wet)
        if (down_[c] >= 0 && kind_[down_[c]] == kSea) point_[down_[c]] = jitteredPoint(down_[c]);

    // Water levels, upstream first. A river's water lies a block under the ground at its point, but never above
    // the water upstream of it; a lake is flat, at its filled level or the lowest river flowing into it.
    constexpr float kUnset = std::numeric_limits<float>::infinity();
    level_.assign(kCells, kUnset);
    std::vector<int32_t> lakeCells;
    for (int32_t c : order) {
        if (kind_[c] == kRiver) {
            float lvl = ground[c] - 1.0f;
            for (uint32_t k = upStart[c]; k < upStart[c + 1]; ++k) lvl = std::min(lvl, level_[up[k]]);
            level_[c] = std::max(lvl, static_cast<float>(planet::kSeaLevel));
        } else if (kind_[c] == kLake && level_[c] == kUnset) {
            // The whole lake at once: flood its cells, then take the lowest of its level and its inflows.
            lakeCells.clear();
            lakeCells.push_back(c);
            level_[c] = 0.0f;  // marks it as gathered
            float lvl = filled[c];
            for (size_t k = 0; k < lakeCells.size(); ++k) {
                const int32_t l = lakeCells[k];
                lvl = std::min(lvl, filled[l]);
                for (int32_t n : nb[l])
                    if (kind_[n] == kLake && level_[n] == kUnset) {
                        level_[n] = 0.0f;
                        lakeCells.push_back(n);
                    }
            }
            for (int32_t l : lakeCells)
                for (uint32_t k = upStart[l]; k < upStart[l + 1]; ++k)
                    if (kind_[up[k]] == kRiver && level_[up[k]] != kUnset) lvl = std::min(lvl, level_[up[k]]);
            lvl = std::max(lvl, static_cast<float>(planet::kSeaLevel));
            for (int32_t l : lakeCells) level_[l] = lvl;
        }
    }
    mainUp_.assign(kCells, -1);
    for (int32_t c : wet) {
        float most = -1.0f;
        for (uint32_t k = upStart[c]; k < upStart[c + 1]; ++k)
            if (flow[up[k]] > most) most = flow[up[k]], mainUp_[c] = up[k];
    }
    for (int c = 0; c < kCells; ++c) {
        if (kind_[c] == kSea) level_[c] = static_cast<float>(planet::kSeaLevel);
        else if (level_[c] == kUnset) level_[c] = 0.0f;
    }

    halfWidth_.assign(kCells, 0.0f);
    depth_.assign(kCells, 0.0f);
    for (int c = 0; c < kCells; ++c) {
        if (kind_[c] == kRiver) {
            ++riverCells_;
            halfWidth_[c] = std::min(1.5f + 1.1f * std::sqrt(flow[c] / kRiverFlow), 16.0f);
            depth_[c] = std::min(1.5f + 0.45f * halfWidth_[c], 8.0f);
        } else if (kind_[c] == kLake) {
            ++lakeCells_;
            halfWidth_[c] = 2.5f;  // for the outlet segment
            depth_[c] = 2.5f;
        }
    }

    // Near lists: every cell within two cells of a wet cell's point can be reached by its segment's valley.
    std::vector<std::pair<int32_t, int32_t>> pairs;  // (cell, wet cell)
    for (int32_t c : wet) {
        const int face = c / (G * G), y = (c / G) % G, x = c % G;
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) pairs.emplace_back(wrapCell(face, x + dx, y + dy), c);
    }
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    nearStart_.assign(kCells + 1, 0);
    for (const auto& [cell, w] : pairs) ++nearStart_[cell + 1];
    for (int c = 0; c < kCells; ++c) nearStart_[c + 1] += nearStart_[c];
    near_.resize(pairs.size());
    for (size_t n = 0; n < pairs.size(); ++n) near_[n] = pairs[n].second;

    if (std::getenv("WORLDTHING_RIVER_DEBUG")) {
        double longest = 0.0;
        int over = 0;
        for (int32_t c : wet) {
            if (down_[c] < 0) continue;
            const double len = glm::length(point_[down_[c]] - point_[c]) * planet::kRadius;
            longest = std::max(longest, len);
            if (len > 600.0) {
                ++over;
                if (over < 6)
                    std::printf("[rivers] long segment %d (face %d) -> %d (face %d): %.0f blocks, kinds %d %d\n", c,
                                c / (G * G), down_[c], down_[c] / (G * G), len, kind_[c], kind_[down_[c]]);
            }
        }
        std::printf("[rivers] longest segment %.0f blocks, %d over 600\n", longest, over);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[rivers] %zu river cells, %zu lake cells, %.0f ms\n", riverCells_, lakeCells_, ms);
}

std::optional<Rivers::Hit> Rivers::query(const glm::dvec3& dir) const {
    const planet::LatticePos lp = planet::worldToLattice(dir);
    // Nothing wet within two cells (most of the planet): no river or lake reaches here.
    const int cell = cellAt(lp.face, lp.u, lp.v);
    const uint32_t begin = nearStart_[cell], end = nearStart_[cell + 1];
    if (begin == end) return std::nullopt;

    // Lakes: the lake cells' indicator, interpolated between cell centres, outlines smooth rounded lakes.
    {
        const double gx = lp.u / kCell - 0.5, gy = lp.v / kCell - 0.5;
        const int x0 = static_cast<int>(std::floor(gx)), y0 = static_cast<int>(std::floor(gy));
        // Smoothstepped weights round the outline off (plain bilinear gives diamonds).
        auto smooth = [](double t) { return t * t * (3.0 - 2.0 * t); };
        const double fx = smooth(gx - x0), fy = smooth(gy - y0);
        double mask = 0.0, bestW = 0.0;
        float level = 0.0f;
        for (int j = 0; j < 2; ++j)
            for (int i = 0; i < 2; ++i) {
                const int c = wrapCell(lp.face, x0 + i, y0 + j);
                if (kind_[c] != kLake) continue;
                const double w = (i ? fx : 1.0 - fx) * (j ? fy : 1.0 - fy);
                mask += w;
                if (w > bestW) bestW = w, level = level_[c];
            }
        if (mask > 0.0) {
            // Ragged, natural shorelines: bays and points from noise.
            const glm::dvec3 p = dir * planet::kRadius;
            mask += terrain_.noise(p / 160.0 + glm::dvec3(-7.0, 19.0, 3.0)) * 0.22 +
                    terrain_.noise(p / 45.0 + glm::dvec3(40.0, -2.0, 11.0)) * 0.07;
            if (mask > 0.12) return Hit{true, std::min(mask, 1.0), 0.0, 0.0, 0.0, level};
        }
    }

    // Meanders: the query point is warped by a smooth noise, so the straight segments wind.
    const glm::dvec3 p = dir * planet::kRadius;
    const glm::dvec3 warp(terrain_.noise(p / 240.0 + glm::dvec3(9.0, 3.0, -21.0)),
                          terrain_.noise(p / 240.0 + glm::dvec3(-14.0, 40.0, 6.0)),
                          terrain_.noise(p / 240.0 + glm::dvec3(33.0, -8.0, 12.0)));
    const glm::dvec3 q = glm::normalize(dir + warp * (45.0 / planet::kRadius));

    std::optional<Hit> best;
    double bestScore = std::numeric_limits<double>::infinity();
    for (uint32_t k = begin; k < end; ++k) {
        const int32_t s = near_[k];
        const int32_t d = down_[s];
        if (d < 0 || (kind_[s] == kLake && kind_[d] == kLake)) continue;
        // A Catmull-Rom curve from s's point to d's, through the points before and after, in four straight
        // pieces: rivers bend smoothly instead of zigzagging from cell to cell.
        const glm::dvec3 p1 = point_[s], p2 = point_[d];
        if (glm::dot(q - p1, q - p1) > 4.0 * glm::dot(p2 - p1, p2 - p1) + 1e-12 &&
            glm::dot(q - p2, q - p2) > 4.0 * glm::dot(p2 - p1, p2 - p1) + 1e-12)
            continue;  // too far from either end for any piece of this segment
        const glm::dvec3 p0 = mainUp_[s] >= 0 ? point_[mainUp_[s]] : p1 - (p2 - p1);
        const int32_t dd = down_[d];
        const glm::dvec3 p3 = (kind_[d] != kSea && dd >= 0) ? point_[dd] : p2 + (p2 - p1);
        auto curve = [&](double t) {
            const double t2 = t * t, t3 = t2 * t;
            return 0.5 * ((2.0 * p1) + (p2 - p0) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                          (3.0 * p1 - p0 - 3.0 * p2 + p3) * t3);
        };
        double dist2 = std::numeric_limits<double>::infinity(), t = 0.0;
        glm::dvec3 a = p1;
        for (int piece = 0; piece < 4; ++piece) {
            const glm::dvec3 b = piece == 3 ? p2 : curve((piece + 1) * 0.25);
            const glm::dvec3 ab = b - a;
            const double f = std::clamp(glm::dot(q - a, ab) / std::max(glm::dot(ab, ab), 1e-30), 0.0, 1.0);
            const glm::dvec3 e = q - (a + ab * f);
            if (const double d2 = glm::dot(e, e); d2 < dist2) dist2 = d2, t = (piece + f) * 0.25;
            a = b;
        }
        const double dist = std::sqrt(dist2) * planet::kRadius;
        const bool downRiver = kind_[d] == kRiver;
        const double w0 = kind_[s] == kRiver ? halfWidth_[s] : (downRiver ? halfWidth_[d] : halfWidth_[s]);
        const double w1 = downRiver ? halfWidth_[d] : w0;
        const double width = w0 + (w1 - w0) * t;
        const double d0 = kind_[s] == kRiver ? depth_[s] : (downRiver ? depth_[d] : depth_[s]);
        const double d1 = downRiver ? depth_[d] : d0;
        const double reach = width * (1.0 + kValleyScale) + kValleyBase;
        if (dist > reach) continue;
        const double score = dist - width;
        if (score >= bestScore) continue;
        bestScore = score;
        const double level = level_[s] + (level_[d] - level_[s]) * t;
        best = Hit{false, 0.0, dist, width, d0 + (d1 - d0) * t, level};
    }
    return best;
}
