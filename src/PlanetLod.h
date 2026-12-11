#pragma once

#include "ChunkMesher.h"
#include "JobSystem.h"
#include "Renderer.h"
#include "Terrain.h"

#include <glm/glm.hpp>

#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// Chunked LOD over the six cube-face quadtrees.
//
// Each frame the quadtrees are walked from the camera position: a node splits when the camera is
// within kSplitFactor node widths of it. Desired leaves are generated and meshed on worker threads.
// While they load, the previously drawn coverage stays up: a parent keeps drawing until all of its
// children are ready, and children keep drawing until a merged parent is ready, so the surface never
// has holes once it has loaded.
class PlanetLod {
public:
    PlanetLod(Renderer& renderer, const Terrain& terrain);
    // Stops the workers, then frees every node's GPU buffers (deferred past the frames still in flight).
    ~PlanetLod();
    PlanetLod(const PlanetLod&) = delete;
    PlanetLod& operator=(const PlanetLod&) = delete;

    // camPos is planet-local; viewProj is the camera-relative view-projection used for frustum culling.
    // Terrain nodes in view (and above the horizon) go to `terrain`, for the GPU to cull further and draw;
    // translucent water to `waterDraws`, sorted far to near.
    void update(const glm::dvec3& camPos, const glm::mat4& viewProj, std::vector<TerrainHandle>& terrain,
                std::vector<DrawCmd>& waterDraws);

    // Shadow casters for each cascade, from the nodes the last update() chose to draw (before frustum
    // culling: casters outside the view still throw shadows into it). Appends to `out`.
    void collectShadowCasters(const CascadeSet& cascades, const std::array<bool, kShadowCascades>& wanted,
                              std::array<std::vector<TerrainHandle>, kShadowCascades>& out) const;

    // Drawn terrain nodes whose bounds come within radius of the camera (the precipitation occlusion map).
    void collectNear(float radius, std::vector<TerrainHandle>& out) const;

    // The last update()'s frustum planes (camera-relative, normalised: left, right, bottom, top, near).
    const glm::vec4* frustumPlanes() const { return frustum_; }
    size_t horizonCulled() const { return horizonCulled_; }

    // Rebuilds the full-resolution nodes touching a column after an edit.
    void invalidateColumn(int face, int i, int j);

    size_t drawnNodes() const { return drawnCount_; }
    size_t loadedNodes() const { return entries_.size(); }
    size_t jobsInFlight() const { return inFlight_; }
    // Nothing wanted is missing: no jobs running, none waiting to start or to upload.
    // Render distance (the Video Settings menu): nodes split when the camera is closer than this many node
    // widths. Shared by every PlanetLod (the title showcase and the played world).
    static void setSplitFactor(double f) { splitFactor_.store(f, std::memory_order_relaxed); }
    bool idle() const { return inFlight_ == 0 && requests_.empty() && toUpload_.empty(); }

    // Worker mesh-build times since the last call, by level (index planet::kMaxLevel + 1 = all levels).
    struct BuildStats {
        double totalMs[planet::kMaxLevel + 2]{};
        uint32_t count[planet::kMaxLevel + 2]{};
        double avgMs(int level) const { return count[level] ? totalMs[level] / count[level] : 0.0; }
        uint32_t skipped = 0;  // jobs dropped unbuilt: their node was no longer wanted when a worker got to them
        uint32_t discarded = 0;  // built, but evicted or edited before upload
    };
    BuildStats takeBuildStats();

    // Main-thread time of the last update(), by stage (ms).
    struct UpdateTimings {
        double receive = 0.0, walk = 0.0, submit = 0.0, evict = 0.0;
        size_t uploads = 0;
    };
    const UpdateTimings& updateTimings() const { return updateTimings_; }

private:
    struct Entry {
        TerrainHandle terrain = kNoTerrain;
        MeshHandle waterMesh = kNoMesh;
        bool hasMesh = false;          // a mesh (possibly empty or stale) is available to draw
        uint64_t generation = 0;       // content version wanted
        uint64_t meshGeneration = 0;   // content version of the current mesh
        uint64_t inFlightGeneration = 0;
        bool inFlight = false;
        // While a build is queued or running: the last frame the walk still wanted it. A worker that picks
        // the job up after the node fell out of the wanted set skips the build.
        std::shared_ptr<std::atomic<uint64_t>> wantedFrame;
        uint64_t lastUsedFrame = 0;
        glm::dvec3 origin{0.0};
        glm::vec3 boundsCenter{0.0f};
        float boundsRadius = 0.0f;
    };

    struct Bounds {
        glm::dvec3 center;  // footprint centre on the sea-level sphere
        glm::dvec3 normal;  // planet up at the centre
        double radius;      // footprint radius
    };

    static Bounds computeBounds(const NodeKey& key);
    const Bounds& nodeBounds(const NodeKey& key) const;  // cached: the walk asks for every visited node
    double distanceTo(const NodeKey& key) const;
    bool shouldSplit(const NodeKey& key) const;
    bool ready(const NodeKey& key) const;
    bool childrenReady(const NodeKey& key) const;

    Entry& touch(const NodeKey& key);
    bool walk(const NodeKey& key, std::vector<NodeKey>& out);
    void draw(const NodeKey& key);
    void receiveResults();
    void submitJobs();
    void evictUnused();

    Renderer& renderer_;
    const Terrain& terrain_;

    std::unordered_map<NodeKey, Entry, NodeKeyHash> entries_;
    mutable std::unordered_map<NodeKey, Bounds, NodeKeyHash> boundsCache_;
    uint64_t frame_ = 0;
    uint64_t nextGeneration_ = 1;

    // Per-frame state.
    glm::dvec3 camPos_{0.0};
    glm::vec4 frustum_[5]{};
    std::vector<TerrainHandle>* draws_ = nullptr;
    size_t horizonCulled_ = 0;
    std::vector<DrawCmd>* waterDraws_ = nullptr;
    std::vector<NodeKey> requests_;
    std::vector<std::pair<double, NodeKey>> sortedRequests_;  // submitJobs scratch
    static std::atomic<double> splitFactor_;
    std::vector<NodeKey> drawList_;
    size_t drawnCount_ = 0;
    UpdateTimings updateTimings_;

    std::atomic<uint64_t> currentFrame_{0};  // frame_, for the workers

    std::mutex resultMutex_;
    std::vector<NodeMesh> results_;  // filled by workers
    BuildStats buildStats_;          // filled by workers, under resultMutex_
    std::deque<NodeMesh> toUpload_;  // received, waiting for this frame's upload budget
    size_t inFlight_ = 0;
    uint32_t discarded_ = 0;  // main thread only

    JobSystem jobs_;  // declared last: joined first, before anything its jobs touch is destroyed
};
