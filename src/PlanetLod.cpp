#include "PlanetLod.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <set>
#include <thread>
#include <utility>

namespace {

constexpr double kTerrainMargin = 700;  // max |height| of terrain, for conservative node bounds
constexpr size_t kMaxUploadsPerFrame = 24;
constexpr uint64_t kEvictAfterFrames = 90;

NodeKey rootKey(int face) { return {static_cast<uint8_t>(face), planet::kMaxLevel, 0, 0}; }

unsigned workerCount() {
    const unsigned hw = std::thread::hardware_concurrency();
    return hw > 3 ? hw - 2 : 1;
}

}  // namespace

PlanetLod::PlanetLod(Renderer& renderer, const Terrain& terrain)
    : renderer_(renderer), terrain_(terrain), jobs_(workerCount()) {}

PlanetLod::~PlanetLod() {
    jobs_.shutdown();  // no worker may still be meshing from the terrain or posting results
    for (auto& [key, e] : entries_) {
        renderer_.destroyTerrain(e.terrain);
        renderer_.destroyMesh(e.waterMesh);
    }
}

const PlanetLod::Bounds& PlanetLod::nodeBounds(const NodeKey& key) const {
    if (boundsCache_.size() > 200000) boundsCache_.clear();  // a long flight: start over
    auto [it, added] = boundsCache_.try_emplace(key);
    if (added) it->second = computeBounds(key);
    return it->second;
}

PlanetLod::Bounds PlanetLod::computeBounds(const NodeKey& key) {
    const double size = static_cast<double>(planet::kChunkSize) * key.cellSize();
    const double i0 = key.firstColumnI(), j0 = key.firstColumnJ();
    const glm::dvec3 normal = planet::latticeDir(key.face, i0 + size * 0.5, j0 + size * 0.5);
    double radius = 0.0;
    for (int c = 0; c < 4; ++c) {
        const glm::dvec3 corner =
            planet::latticeDir(key.face, i0 + (c & 1) * size, j0 + (c >> 1) * size) * planet::kRadius;
        radius = std::max(radius, glm::length(corner - normal * planet::kRadius));
    }
    return {normal * planet::kRadius, normal, radius};
}

// Gap between the camera and a node's footprint, treating the node as a disc on the sea-level
// sphere that extends kTerrainMargin up and down.
double PlanetLod::distanceTo(const NodeKey& key) const {
    const Bounds& b = nodeBounds(key);
    const glm::dvec3 d = camPos_ - b.center;
    const double vertical = glm::dot(d, b.normal);
    const double horizontal = glm::length(d - b.normal * vertical);
    const double hGap = std::max(0.0, horizontal - b.radius);
    const double vGap = std::max(0.0, std::abs(vertical) - kTerrainMargin);
    return std::sqrt(hGap * hGap + vGap * vGap);
}

std::atomic<double> PlanetLod::splitFactor_{2.0};

bool PlanetLod::shouldSplit(const NodeKey& key) const {
    return key.level > 0 &&
           distanceTo(key) < splitFactor_.load(std::memory_order_relaxed) * planet::kChunkSize * key.cellSize();
}

bool PlanetLod::ready(const NodeKey& key) const {
    const auto it = entries_.find(key);
    return it != entries_.end() && it->second.hasMesh;
}

bool PlanetLod::childrenReady(const NodeKey& key) const {
    for (int c = 0; c < 4; ++c)
        if (!ready(key.child(c))) return false;
    return true;
}

PlanetLod::Entry& PlanetLod::touch(const NodeKey& key) {
    auto [it, inserted] = entries_.try_emplace(key);
    if (inserted) it->second.generation = nextGeneration_++;
    it->second.lastUsedFrame = frame_;
    return it->second;
}

// One pass over the desired quadtree: requests missing leaves, appends the nodes to draw to `out`, and
// returns whether the subtree can be drawn without holes right now. Each node's split test runs once.
//
// A split node whose children cannot all be drawn yet keeps drawing its own (coarser) mesh if it has
// one; a leaf without a mesh yet keeps drawing its four children if those are all ready.
bool PlanetLod::walk(const NodeKey& key, std::vector<NodeKey>& out) {
    if (shouldSplit(key)) {
        const size_t mark = out.size();
        bool all = true;
        for (int c = 0; c < 4; ++c) all = walk(key.child(c), out) && all;  // every child: requests too
        if (all) return true;
        if (!ready(key)) return false;  // draw whatever the children have
        out.resize(mark);                // children still loading: keep the coarser mesh up
        out.push_back(key);
        return true;
    }

    Entry& e = touch(key);
    if (!e.inFlight && e.meshGeneration != e.generation) requests_.push_back(key);
    else if (e.inFlight && e.wantedFrame) e.wantedFrame->store(frame_, std::memory_order_relaxed);
    if (e.hasMesh) {
        out.push_back(key);
        return true;
    }
    if (key.level > 0 && childrenReady(key)) {
        for (int c = 0; c < 4; ++c) out.push_back(key.child(c));  // merged parent still loading
        return true;
    }
    return false;
}

void PlanetLod::draw(const NodeKey& key) {
    Entry& e = entries_.at(key);
    e.lastUsedFrame = frame_;
    if (e.terrain == kNoTerrain && e.waterMesh == kNoMesh) return;

    const glm::dvec3 offsetD = e.origin - camPos_;
    const glm::vec3 offset(offsetD);
    const glm::vec3 center = offset + e.boundsCenter;
    for (const glm::vec4& plane : frustum_)
        if (glm::dot(glm::vec3(plane), center) + plane.w < -e.boundsRadius) return;

    // Horizon: hidden when every line of sight to the node's bounding sphere passes through the planet's solid
    // core (the sphere below the deepest terrain). The bounds are shrunk into the core's radius instead: the
    // segment from the camera to the centre must cross a sphere smaller by the bounding radius.
    const double core = planet::kRadius - kTerrainMargin - e.boundsRadius;
    if (core > 0.0) {
        const glm::dvec3 d = offsetD + glm::dvec3(e.boundsCenter);  // camera -> centre
        const double t = std::clamp(-glm::dot(camPos_, d) / glm::dot(d, d), 0.0, 1.0);
        const glm::dvec3 closest = camPos_ + d * t;
        if (glm::dot(closest, closest) < core * core && glm::dot(camPos_, camPos_) > core * core) {
            ++horizonCulled_;
            return;
        }
    }

    if (e.terrain != kNoTerrain) draws_->push_back(e.terrain);
    if (e.waterMesh != kNoMesh) {
        const DrawPush push{glm::translate(glm::mat4(1.0f), offset), glm::vec4(1.0f, 1.0f, 1.0f, 0.0f)};
        waterDraws_->push_back({e.waterMesh, push});
    }
    ++drawnCount_;
}

void PlanetLod::receiveResults() {
    {
        std::lock_guard lock(resultMutex_);
        inFlight_ -= results_.size();
        for (NodeMesh& r : results_) {
            if (!r.skipped) {
                toUpload_.push_back(std::move(r));
                continue;
            }
            // Skipped builds have nothing to upload: free the node for a new request right away.
            const auto it = entries_.find(r.key);
            if (it != entries_.end() && it->second.inFlight && it->second.inFlightGeneration == r.generation) {
                it->second.inFlight = false;
                it->second.wantedFrame.reset();
            }
        }
        results_.clear();
    }

    updateTimings_.uploads = 0;
    for (size_t n = 0; n < kMaxUploadsPerFrame && !toUpload_.empty(); ++n) {
        NodeMesh r = std::move(toUpload_.front());
        toUpload_.pop_front();

        const auto it = entries_.find(r.key);
        if (it == entries_.end()) {  // evicted while generating
            ++discarded_;
            continue;
        }
        Entry& e = it->second;
        if (e.inFlight && e.inFlightGeneration == r.generation) {
            e.inFlight = false;
            e.wantedFrame.reset();
        }
        if (r.generation != e.generation) {  // edited since: a rebuild will be requested
            ++discarded_;
            continue;
        }

        renderer_.destroyTerrain(e.terrain);
        renderer_.destroyMesh(e.waterMesh);
        e.terrain = r.terrain.empty() ? kNoTerrain
                                      : renderer_.uploadTerrain(r.terrain, r.origin, r.boundsCenter, r.boundsRadius);
        e.waterMesh = r.water.indices.empty() ? kNoMesh : renderer_.uploadMesh(r.water);
        e.hasMesh = true;
        ++updateTimings_.uploads;
        e.meshGeneration = r.generation;
        e.origin = r.origin;
        e.boundsCenter = r.boundsCenter;
        e.boundsRadius = r.boundsRadius;
    }
}

void PlanetLod::submitJobs() {
    std::vector<std::pair<double, NodeKey>>& sorted = sortedRequests_;  // reused: no allocation per frame
    sorted.clear();
    sorted.reserve(requests_.size());
    for (const NodeKey& k : requests_) sorted.emplace_back(distanceTo(k), k);
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    // Slots only free up when the main thread receives results (once per frame), so a deep queue keeps the
    // workers busy between frames. Jobs the camera has left behind are skipped cheaply by the workers.
    const size_t maxInFlight = jobs_.threadCount() * 6;
    for (const auto& [dist, key] : sorted) {
        if (inFlight_ >= maxInFlight) break;
        Entry& e = entries_.at(key);
        e.inFlight = true;
        e.inFlightGeneration = e.generation;
        e.wantedFrame = std::make_shared<std::atomic<uint64_t>>(frame_);
        ++inFlight_;
        jobs_.submit([this, key, gen = e.generation, wanted = e.wantedFrame] {
            // Left behind by the camera (more than a couple of frames unwanted): skip the build.
            if (currentFrame_.load(std::memory_order_relaxed) > wanted->load(std::memory_order_relaxed) + 2) {
                NodeMesh skipped;
                skipped.key = key;
                skipped.generation = gen;
                skipped.skipped = true;
                std::lock_guard lock(resultMutex_);
                results_.push_back(std::move(skipped));
                ++buildStats_.skipped;
                return;
            }
            const auto start = std::chrono::steady_clock::now();
            NodeMesh mesh = buildNodeMesh(terrain_, key, gen);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::lock_guard lock(resultMutex_);
            results_.push_back(std::move(mesh));
            for (int slot : {int(key.level), planet::kMaxLevel + 1}) {
                buildStats_.totalMs[slot] += ms;
                ++buildStats_.count[slot];
            }
        });
    }
}

PlanetLod::BuildStats PlanetLod::takeBuildStats() {
    std::lock_guard lock(resultMutex_);
    BuildStats out = std::exchange(buildStats_, {});
    out.discarded = std::exchange(discarded_, 0);
    return out;
}

void PlanetLod::evictUnused() {
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.lastUsedFrame + kEvictAfterFrames < frame_) {
            renderer_.destroyTerrain(it->second.terrain);
            renderer_.destroyMesh(it->second.waterMesh);
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

void PlanetLod::update(const glm::dvec3& camPos, const glm::mat4& viewProj, std::vector<TerrainHandle>& draws,
                       std::vector<DrawCmd>& waterDraws) {
    ++frame_;
    currentFrame_.store(frame_, std::memory_order_relaxed);
    camPos_ = camPos;
    draws_ = &draws;
    waterDraws_ = &waterDraws;
    drawnCount_ = 0;

    // Gribb-Hartmann planes (left, right, bottom, top, near); the far plane is at infinity.
    auto row = [&](int r) { return glm::vec4(viewProj[0][r], viewProj[1][r], viewProj[2][r], viewProj[3][r]); };
    frustum_[0] = row(3) + row(0);
    frustum_[1] = row(3) - row(0);
    frustum_[2] = row(3) + row(1);
    frustum_[3] = row(3) - row(1);
    frustum_[4] = row(3) - row(2);
    for (glm::vec4& plane : frustum_) plane /= glm::length(glm::vec3(plane));
    horizonCulled_ = 0;

    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    const auto t0 = Clock::now();
    receiveResults();
    const auto t1 = Clock::now();

    requests_.clear();
    drawList_.clear();
    for (int f = 0; f < 6; ++f) walk(rootKey(f), drawList_);
    for (const NodeKey& key : drawList_) draw(key);

    // Translucent: far to near, by node origin.
    std::sort(waterDraws.begin(), waterDraws.end(), [](const DrawCmd& a, const DrawCmd& b) {
        return glm::dot(glm::vec3(a.push.model[3]), glm::vec3(a.push.model[3])) >
               glm::dot(glm::vec3(b.push.model[3]), glm::vec3(b.push.model[3]));
    });
    const auto t2 = Clock::now();

    submitJobs();
    const auto t3 = Clock::now();
    evictUnused();
    const auto t4 = Clock::now();
    updateTimings_.receive = ms(t0, t1);
    updateTimings_.walk = ms(t1, t2);
    updateTimings_.submit = ms(t2, t3);
    updateTimings_.evict = ms(t3, t4);
}

void PlanetLod::collectShadowCasters(const CascadeSet& cascades, const std::array<bool, kShadowCascades>& wanted,
                                     std::array<std::vector<TerrainHandle>, kShadowCascades>& out) const {
    for (const NodeKey& key : drawList_) {
        const auto it = entries_.find(key);
        if (it == entries_.end() || it->second.terrain == kNoTerrain) continue;
        const Entry& e = it->second;
        const glm::vec3 center = glm::vec3(e.origin - camPos_) + e.boundsCenter;
        for (int i = 0; i < kShadowCascades; ++i)
            if (wanted[i] && cascades.mayCast(i, center, e.boundsRadius)) out[i].push_back(e.terrain);
    }
}

void PlanetLod::collectNear(float radius, std::vector<TerrainHandle>& out) const {
    for (const NodeKey& key : drawList_) {
        const auto it = entries_.find(key);
        if (it == entries_.end() || it->second.terrain == kNoTerrain) continue;
        const Entry& e = it->second;
        const glm::vec3 center = glm::vec3(e.origin - camPos_) + e.boundsCenter;
        if (glm::length(center) - e.boundsRadius < radius) out.push_back(e.terrain);
    }
}

void PlanetLod::invalidateColumn(int face, int i, int j) {
    // Sky light reaches 15 columns, so an edit can darken or light nodes that far away. The offsets cover
    // every node within that reach (nodes are wider than it).
    std::set<std::tuple<int, int, int>> nodes;
    constexpr int kOffsets[] = {-15, -1, 0, 1, 15};
    for (int dj : kOffsets)
        for (int di : kOffsets) {
            const planet::Column c = planet::wrapColumn(face, i + di, j + dj);
            nodes.insert({c.face, c.i / planet::kChunkSize, c.j / planet::kChunkSize});
        }
    for (const auto& [f, x, y] : nodes) {
        const auto it = entries_.find({static_cast<uint8_t>(f), 0, static_cast<uint16_t>(x), static_cast<uint16_t>(y)});
        if (it != entries_.end()) it->second.generation = nextGeneration_++;
    }
}
