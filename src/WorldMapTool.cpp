#include "WorldMapTool.h"

#include "Rivers.h"
#include "Terrain.h"
#include "WorldMap.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

// Minimal PNG writer: RGB, stored (uncompressed) deflate blocks.
uint32_t crc32(const uint8_t* data, size_t n, uint32_t crc = 0xffffffffu) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
    return crc;
}

bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgb) {
    std::vector<uint8_t> raw;
    raw.reserve(size_t(h) * (w * 3 + 1));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb.begin() + size_t(y) * w * 3, rgb.begin() + size_t(y + 1) * w * 3);
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) a = (a + v) % 65521, b = (b + a) % 65521;
    for (size_t off = 0; off < raw.size();) {
        const size_t len = std::min<size_t>(65535, raw.size() - off);
        z.push_back(off + len == raw.size() ? 1 : 0);
        z.push_back(len & 0xff);
        z.push_back(len >> 8);
        z.push_back(~len & 0xff);
        z.push_back((~len >> 8) & 0xff);
        z.insert(z.end(), raw.begin() + off, raw.begin() + off + len);
        off += len;
    }
    const uint32_t adler = (b << 16) | a;
    for (int s = 24; s >= 0; s -= 8) z.push_back((adler >> s) & 0xff);

    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    auto be32 = [&](uint32_t v) {
        const uint8_t bytes[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
        std::fwrite(bytes, 1, 4, f);
    };
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be32(static_cast<uint32_t>(data.size()));
        std::vector<uint8_t> td(type, type + 4);
        td.insert(td.end(), data.begin(), data.end());
        std::fwrite(td.data(), 1, td.size(), f);
        be32(crc32(td.data(), td.size()) ^ 0xffffffffu);
    };
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    std::fwrite(sig, 1, 8, f);
    std::vector<uint8_t> ihdr = {uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w),
                                 uint8_t(h >> 24), uint8_t(h >> 16), uint8_t(h >> 8), uint8_t(h), 8, 2, 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    std::fclose(f);
    return true;
}

glm::vec3 biomeColor(Biome b) {
    switch (b) {
        case Biome::Ocean: return {40, 80, 160};
        case Biome::DeepOcean: return {20, 45, 110};
        case Biome::FrozenOcean: return {150, 180, 220};
        case Biome::River: return {70, 130, 230};
        case Biome::Beach: return {230, 215, 150};
        case Biome::StonyShore: return {130, 130, 130};
        case Biome::IceCap: return {250, 252, 255};
        case Biome::Tundra: return {150, 170, 150};
        case Biome::Alpine: return {225, 230, 240};
        case Biome::Mountain: return {120, 115, 110};
        case Biome::Taiga: return {50, 100, 80};
        case Biome::Forest: return {40, 130, 40};
        case Biome::BirchForest: return {100, 160, 80};
        case Biome::Plains: return {140, 190, 90};
        case Biome::Steppe: return {185, 185, 110};
        case Biome::Swamp: return {80, 100, 50};
        case Biome::Jungle: return {20, 160, 30};
        case Biome::Savanna: return {190, 170, 80};
        case Biome::Desert: return {240, 210, 130};
        case Biome::Badlands: return {200, 100, 50};
        default: return {255, 0, 255};
    }
}

glm::vec3 ramp(float t, std::initializer_list<glm::vec3> stops) {
    t = std::clamp(t, 0.0f, 1.0f) * (stops.size() - 1);
    const int i = std::min(static_cast<int>(t), static_cast<int>(stops.size()) - 2);
    return glm::mix(stops.begin()[i], stops.begin()[i + 1], t - i);
}

}  // namespace

void writeWorldMaps(const Terrain& terrain, const std::string& base) {
    const auto t0 = std::chrono::steady_clock::now();
    const int W = std::getenv("WORLDTHING_WORLDMAP_WIDTH") ? std::atoi(std::getenv("WORLDTHING_WORLDMAP_WIDTH")) : 2048;
    const int H = W / 2;
    std::vector<ColumnInfo> info(size_t(W) * H);
    std::vector<float> height(size_t(W) * H), temp(size_t(W) * H), precip(size_t(W) * H);
    std::vector<uint8_t> river(size_t(W) * H, 0);  // a river channel within half a pixel
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t)
        pool.emplace_back([&] {
            for (int y; (y = next.fetch_add(1)) < H;) {
                const double lat = (0.5 - (y + 0.5) / H) * glm::pi<double>();
                for (int x = 0; x < W; ++x) {
                    const double lon = ((x + 0.5) / W) * glm::two_pi<double>() - glm::pi<double>();
                    const glm::dvec3 dir(std::cos(lat) * std::cos(lon), std::sin(lat), std::cos(lat) * std::sin(lon));
                    const Terrain::Shape s = terrain.shape(dir);
                    const size_t i = size_t(y) * W + x;
                    info[i] = terrain.pickColumn(dir, s);
                    height[i] = static_cast<float>(s.h);
                    temp[i] = info[i].celsius;
                    precip[i] = static_cast<float>(s.precip);
                    const double halfPixel = std::cos(lat) * glm::pi<double>() * planet::kRadius / W;
                    if (const auto r = terrain.rivers().query(dir); r && !r->lake && r->dist < r->width + halfPixel)
                        river[i] = 1;
                }
            }
        });
    for (std::thread& t : pool) t.join();

    // Statistics, weighted by area (cos latitude).
    std::array<double, static_cast<size_t>(Biome::Count)> area{};
    double total = 0.0, sea = 0.0, maxH = -1e9, minH = 1e9;
    for (int y = 0; y < H; ++y) {
        const double wgt = std::cos((0.5 - (y + 0.5) / H) * glm::pi<double>());
        for (int x = 0; x < W; ++x) {
            const size_t i = size_t(y) * W + x;
            total += wgt;
            if (info[i].h < planet::kSeaLevel && info[i].water == planet::kSeaLevel) sea += wgt;
            area[static_cast<size_t>(info[i].biome)] += wgt;
            maxH = std::max(maxH, double(height[i]));
            minH = std::min(minH, double(height[i]));
        }
    }
    std::printf("[worldmap] sea %.1f%% of the surface, land %.1f%%; height %.0f .. %.0f\n", 100.0 * sea / total,
                100.0 * (1.0 - sea / total), minH, maxH);
    for (int b = 0; b < static_cast<int>(Biome::Count); ++b)
        std::printf("[worldmap]   %-13s %5.2f%%\n", biomeName(static_cast<Biome>(b)), 100.0 * area[b] / total);
    std::printf("[worldmap] rivers: %zu river cells, %zu lake cells\n", terrain.rivers().riverCells(),
                terrain.rivers().lakeCells());

    std::vector<uint8_t> img(size_t(W) * H * 3);
    auto write = [&](const char* suffix, auto colorAt) {
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const glm::vec3 c = glm::clamp(colorAt(x, y), glm::vec3(0.0f), glm::vec3(255.0f));
                const size_t o = (size_t(y) * W + x) * 3;
                img[o] = uint8_t(c.r), img[o + 1] = uint8_t(c.g), img[o + 2] = uint8_t(c.b);
            }
        const std::string path = base + suffix;
        std::printf("[worldmap] %s %s\n", writePng(path, W, H, img) ? "wrote" : "could not write", path.c_str());
    };
    // Hillshade from the height differences to the west and north neighbours (pixels are ~130 blocks wide at
    // 2048 across, so exaggerated).
    auto shadeAt = [&](int x, int y) {
        const size_t i = size_t(y) * W + x;
        const float hw = height[size_t(y) * W + (x + W - 1) % W], hn = height[size_t(std::max(y - 1, 0)) * W + x];
        const float hx = std::max(height[i], 0.0f) - std::max(hw, 0.0f), hy = std::max(height[i], 0.0f) - std::max(hn, 0.0f);
        return std::clamp(1.0f + (hx + hy) * 0.01f * (W / 2048.0f), 0.55f, 1.35f);
    };
    write("_biome.png", [&](int x, int y) {
        const size_t i = size_t(y) * W + x;
        glm::vec3 c = biomeColor(info[i].biome);
        if (info[i].ice) c = glm::mix(c, glm::vec3(240.0f), 0.7f);
        if (river[i] && info[i].h >= planet::kSeaLevel - 1) return glm::vec3(30, 90, 255);
        return info[i].h >= info[i].water ? c * shadeAt(x, y) : c;
    });
    write("_height.png", [&](int x, int y) {
        const size_t i = size_t(y) * W + x;
        const float h = height[i];
        if (h < 0.0f) return ramp(-h / 280.0f, {{90, 160, 230}, {40, 90, 180}, {10, 30, 90}});
        if (info[i].water > planet::kSeaLevel && info[i].h < info[i].water) return glm::vec3(60, 140, 255);
        return ramp(h / 650.0f, {{60, 140, 60}, {170, 170, 90}, {140, 100, 60}, {240, 240, 240}}) * shadeAt(x, y);
    });
    write("_temperature.png", [&](int x, int y) {
        return ramp((temp[size_t(y) * W + x] + 30.0f) / 60.0f,
                    {{40, 0, 120}, {40, 80, 230}, {120, 220, 230}, {240, 230, 90}, {230, 60, 20}});
    });
    write("_precipitation.png", [&](int x, int y) {
        return ramp(precip[size_t(y) * W + x], {{170, 110, 40}, {230, 210, 120}, {120, 200, 90}, {20, 90, 160}});
    });
    std::printf("[worldmap] %.1f s\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
}

unsigned worldSeed() {
    const char* env = std::getenv("WORLDTHING_SEED");
    return env ? static_cast<unsigned>(std::strtoul(env, nullptr, 10)) : 1337u;
}

void benchGeneration(const Terrain& terrain) {
    // Land-heavy sample: a patch of columns on one face around a land point, like an LOD node sees them.
    constexpr int kN = 400000;
    std::vector<glm::dvec3> dirs(kN);
    glm::dvec3 centre(1.0, 0.0, 0.0);
    for (int n = 0; n < 20000; ++n) {
        const glm::dvec3 d = glm::normalize(glm::dvec3(std::cos(n * 0.37), std::sin(n * 0.11), std::sin(n * 0.53)));
        if (terrain.height(d) > 20.0) {
            centre = d;
            break;
        }
    }
    const planet::LatticePos lp = planet::worldToLattice(centre);
    for (int n = 0; n < kN; ++n)
        dirs[n] = planet::latticeDir(lp.face, lp.u + (n % 632) * 3.0, lp.v + (n / 632) * 3.0);
    auto time = [&](const char* name, auto fn) {
        const auto t0 = std::chrono::steady_clock::now();
        double sink = 0.0;
        for (const glm::dvec3& d : dirs) sink += fn(d);
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / kN;
        std::printf("[genbench] %-10s %.3f us/column (%g)\n", name, us, sink * 0.0);
    };
    time("noise x10", [&](const glm::dvec3& d) {
        double s = 0.0;
        for (int k = 0; k < 10; ++k) s += terrain.noise(d * (planet::kRadius / (50.0 + k)));
        return s;
    });
    time("map", [&](const glm::dvec3& d) { return double(terrain.worldMap().sample(d).macro); });
    time("rivers", [&](const glm::dvec3& d) { return terrain.rivers().query(d) ? 1.0 : 0.0; });
    time("height", [&](const glm::dvec3& d) { return terrain.height(d); });
    time("column", [&](const glm::dvec3& d) { return double(terrain.column(d).h); });
}
