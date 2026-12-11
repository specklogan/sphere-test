#pragma once

#include "Hud.h"
#include "Mesh.h"
#include "Settings.h"
#include "Shadows.h"
#include "Swapchain.h"
#include "Water.h"
#include "Weather.h"

#include <glm/glm.hpp>

#include <array>
#include <initializer_list>
#include <cstddef>
#include <string>
#include <span>
#include <vector>

// Torches near the camera that light the scene (the nearest ones; must match torchLights in common.glsl).
inline constexpr int kMaxTorchLights = 32;
// Meteors drawn at once (must match meteors in common.glsl and SkyBodies::kMaxMeteors).
inline constexpr int kMaxMeteorDraws = 4;
// Storm systems and lightning bolt segments in the uniforms (must match cyclones and bolts in common.glsl).
inline constexpr int kMaxCyclones = 8;
inline constexpr int kMaxBoltSegments = 96;

// Matches FrameUniforms in the shaders (std140). All positions are camera-relative, planet-local.
struct FrameUniforms {
    glm::mat4 view;        // rotation only: the camera sits at the origin
    glm::mat4 proj;        // reversed-Z, infinite far plane
    glm::mat4 viewProj;    // proj * view, so vertex shaders do one matrix multiply
    glm::vec4 sunDir;      // xyz = unit direction towards the sun
    glm::vec4 sunColor;    // rgb = sun light, a = ambient strength (underwater fog)
    glm::vec4 skyColor;    // rgb = flat sky colour (unused by the atmosphere), a = unused
    glm::vec4 cameraPos;   // xyz = camera position relative to the planet centre
    water::WaterUniforms water;

    // Lighting (shaders/common.glsl documents each field).
    glm::mat4 cascadeVP[kShadowCascades];
    glm::vec4 cascadeSplits;
    glm::vec4 cascadeTexel;
    glm::vec4 viewport;  // set by the renderer
    glm::vec4 atmoRadii;
    glm::vec4 rayleigh;
    glm::vec4 mie;
    glm::vec4 ozone;
    glm::vec4 sunIllum;
    glm::vec4 cloudShell;
    glm::vec4 windRow[3];
    glm::vec4 cloudParams;
    glm::vec4 misc;
    glm::vec4 detail;
    glm::vec4 torchLights[kMaxTorchLights];  // xyz = camera-relative position, w = intensity; detail.y = count

    // Sky bodies (SkyBodies.h): stars, moon, meteors.
    glm::vec4 celestialRow[3];  // planet-local -> celestial (inertial) directions, by rows
    glm::vec4 moonRow[3];       // planet-local -> moon body frame, by rows
    glm::vec4 moonDir;          // xyz = camera -> moon, w = cos(angular radius)
    glm::vec4 moonSunDir;       // xyz = moon -> sun, w = illuminated fraction
    glm::vec4 moonIllum;        // rgb = moonlight illuminance above the atmosphere, w = earthshine
    glm::vec4 moonTint;         // rgb = sunlight reaching the moon (lunar eclipse), w = unused
    glm::vec4 skyParams;        // x = time (s, wrapped), y = star brightness, z = key light is the moon, w = meteors
    glm::vec4 meteors[2 * kMaxMeteorDraws];  // per meteor: (start dir, progress 0..1), (end dir, brightness)

    // Terrain (GPU-driven). Set by the renderer from TerrainView, except frustum (App).
    glm::vec4 camHi;          // xyz = camera position as a float (high part)
    glm::vec4 camLo;          // xyz = the rest of the double position (low part)
    glm::vec4 frustum[5];     // camera-relative planes (left, right, bottom, top, near), normalised

    // Temporal reprojection (TAA, clouds). Set by App; the renderer clears the history flags after a resize.
    glm::mat4 prevViewProj;   // last frame's proj * view, unjittered
    glm::vec4 taa;            // xy = this frame's jitter (NDC), z = TAA history valid, w = sharpen strength
    glm::vec4 prevCamDelta;   // xyz = camera now - camera last frame, w = cloud history valid

    // Weather (Weather.h, shaders/weather.comp).
    glm::vec4 frontBands[3];  // (cos, sin) of each zonal band's eastward turn for the fronts (WeatherSystems)
    glm::vec4 weatherParams;  // x = front evolution offset, y = sin(sun declination), z = Weather::Override, w = 1 + cube face to recompute (7: all)
    glm::vec4 weatherLocal;   // smoothed at the camera: x = coverage, y = precipitation, z = snow fraction, w = cloud type

    // Precipitation (precip.vert, rain_haze.frag).
    glm::mat4 precipVP;       // camera-relative -> roof/cave occlusion map clip space (top-down orthographic)
    glm::vec4 precipBox;      // xy = camera's lattice (u, v) mod 64, z = camera altitude, w = occlusion map valid
    glm::vec4 precipParams;   // x = inner particles drawn, y = outer particles drawn, z = rate drawn for, w = splashes drawn

    // Weather systems (WeatherSystems.h) and lightning (Lightning.h); common.glsl documents each field.
    glm::vec4 cloudBands[3];
    glm::vec4 bandEdges;
    glm::vec4 cyclones[kMaxCyclones];
    glm::vec4 cycloneShape[kMaxCyclones];
    glm::vec4 weatherLocal2;
    glm::vec4 weatherExtra;
    glm::vec4 precipWind;
    glm::vec4 lightning;
    glm::vec4 lightningAmbient;
    glm::vec4 bolts[2 * kMaxBoltSegments];

    // Sea spray (spray.vert).
    glm::vec4 sprayParams;  // x = whitecap puffs drawn, y = shore puffs drawn, z = spindrift streaks drawn
};
static_assert(sizeof(water::WaterUniforms) % 16 == 0);
static_assert(offsetof(FrameUniforms, cascadeVP) % 16 == 0);
static_assert(offsetof(FrameUniforms, misc) == offsetof(FrameUniforms, cascadeVP) + 4 * 64 + 13 * 16);
static_assert(offsetof(FrameUniforms, celestialRow) == offsetof(FrameUniforms, torchLights) + kMaxTorchLights * 16);

using MeshHandle = uint32_t;
inline constexpr MeshHandle kNoMesh = ~0u;
// A terrain node uploaded for GPU-driven drawing (its slot in the node table).
using TerrainHandle = uint32_t;
inline constexpr TerrainHandle kNoTerrain = ~0u;

// Matches the push constant block in the shaders.
struct DrawPush {
    glm::mat4 model;  // camera-relative
    glm::vec4 color;  // rgb = tint, a > 0.5 = emissive
};

struct DrawCmd {
    MeshHandle mesh;
    DrawPush push;
};

// What to draw this frame. Water draws are translucent and should be sorted far to near. When
// uniforms.misc.z (shadows on) is set, cascade i is re-rendered from shadow[i] if renderCascade[i]; otherwise
// it keeps what an earlier frame drew (uniforms.cascadeVP[i] must then be that frame's matrix, re-expressed
// relative to the current camera).
struct FrameDrawLists {
    // Terrain nodes to draw: the GPU culls their clusters (frustum, normal cones, occlusion) and draws the rest.
    std::span<const TerrainHandle> terrain;
    // Terrain shadow casters, per cascade (drawn whole: shadow segments only).
    std::array<std::span<const TerrainHandle>, kShadowCascades> terrainShadow;
    std::span<const DrawCmd> opaque;  // other opaque meshes (models)
    std::span<const DrawCmd> water;
    std::array<std::span<const DrawCmd>, kShadowCascades> shadow;
    std::array<bool, kShadowCascades> renderCascade{};
    std::span<const UiVertex> ui;  // HUD triangles over the final image (at most kMaxUiVertices)
    // Precipitation: the terrain drawn into the top-down occlusion map (uniforms.precipVP) when it is refreshed.
    std::span<const TerrainHandle> precipCasters;
    bool renderPrecipOcclusion = false;
    // Towards the shadow-casting light (planet frame): solid clusters facing wholly away from it are not drawn
    // into the cascades (the faces towards the light are always nearer). Zero: draw everything.
    glm::vec3 shadowLightDir{0.0f};
};

// Per-frame timings, in milliseconds. GPU values lag a couple of frames (read once the frame's fence signals)
// and are 0 when the queue has no timestamp support.
struct FrameTimings {
    double cpuWait = 0.0;    // waiting on the frame fence + swapchain acquire
    double cpuRecord = 0.0;  // recording + submit + present
    double gpuUpload = 0.0, gpuAtmosphere = 0.0, gpuShadow = 0.0, gpuOpaque = 0.0, gpuWater = 0.0,
           gpuClouds = 0.0, gpuUnderwater = 0.0, gpuTaa = 0.0, gpuPrecip = 0.0, gpuPost = 0.0;
    // What the frame drew (opaque: the main pass's terrain and models; shadow: every cascade re-rendered). The
    // terrain part of the opaque counts comes back from the GPU a couple of frames late.
    uint32_t opaqueDraws = 0, shadowDraws = 0;
    uint64_t opaqueTriangles = 0, shadowTriangles = 0;
    uint32_t waterDraws = 0;
    uint64_t waterTriangles = 0;
    uint32_t terrainClustersTested = 0;    // clusters of the candidate nodes the GPU culled
    uint32_t terrainClustersOccluded = 0;  // of those, hidden behind the depth pyramid
    bool occlusionPass = false;            // this frame ran the occlusion pass (Renderer: when it pays)
    double gpuTotal() const {
        return gpuUpload + gpuAtmosphere + gpuShadow + gpuOpaque + gpuWater + gpuClouds + gpuUnderwater + gpuTaa +
               gpuPrecip + gpuPost;
    }
};

class Renderer {
public:
    static constexpr uint32_t kMaxUiVertices = 65536;
    // Rain and snow particles (precip.vert): the inner, denser box and the outer one.
    static constexpr uint32_t kPrecipInner = 10000, kPrecipOuter = 14000, kPrecipSplashes = 2000;
    static constexpr uint32_t kPrecipOcclusionSize = 512;  // texels of the top-down occlusion map
    // Sea spray (spray.vert): whitecap puffs, shore puffs, spindrift streaks.
    static constexpr uint32_t kSprayWhitecap = 1500, kSprayShore = 800, kSprayDrift = 400;

    Renderer(VulkanContext& ctx, Swapchain& swapchain);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Queues an upload; the mesh can be drawn from the next drawFrame on.
    MeshHandle uploadMesh(const MeshData& mesh);
    // Frees the mesh once the GPU can no longer be using it.
    void destroyMesh(MeshHandle handle);

    // Terrain nodes (face records, see Mesh.h): the same, for GPU-driven drawing. origin: planet-local; the
    // mesh and its bounding sphere are relative to it.
    TerrainHandle uploadTerrain(const TerrainMesh& mesh, const glm::dvec3& origin, const glm::vec3& boundsCenter,
                                float boundsRadius);
    void destroyTerrain(TerrainHandle handle);
    // Debug: WORLDTHING_NO_CONE_CULL / WORLDTHING_NO_HIZ turn the GPU's cluster tests off (A/B benchmarks).
    static constexpr uint32_t kMaxTerrainNodes = 16384;

    // Returns false when the swapchain must be recreated. When uniforms.water.params.y is set, the underwater
    // fog / light shaft pass runs and the clouds are skipped.
    bool drawFrame(const FrameUniforms& uniforms, const FrameDrawLists& draws);

    // Recreates the screen-sized targets and rebinds resources that live in the swapchain.
    void onSwapchainRecreated();

    const FrameTimings& timings() const { return timings_; }
    // Anti-aliasing (the Video Settings menu; WORLDTHING_AA = taa | msaa | off overrides it): with TAA, App
    // jitters the projection.
    bool taaEnabled() const { return taaEnabled_; }
    // Video settings that rebuild GPU resources. Each waits for the device to go idle, so call them between
    // frames, and only on a change (they do nothing when the value is already in effect).
    void setAntiAliasing(AntiAliasing mode);  // rebuilds the pipelines and the screen-sized images
    void setShadowMapSize(uint32_t size);     // texels per cascade edge; recreates the shadow map
    // Water quality (Video Settings): 0 = low (detail waves), 1 = medium (+ lasting foam, slicks), 2 = high (+ a second
    // detail scale, screen-space reflections and refraction). Takes effect from the next frame.
    void setWaterQuality(int quality) { waterQuality_ = quality; }
    uint32_t shadowMapSize() const { return shadowMapSize_; }
    // Weather: the static climate cubemap (Weather::buildClimateCube, uploaded once), and the weather at the
    // camera read back from the GPU (w < 0 until the first reading arrives).
    void setClimate(const std::vector<uint8_t>& texels);
    const WeatherProbe& weatherProbe() const { return weatherProbe_; }
    bool depthClampEnabled() const { return ctx_.depthClamp; }

    // Debug: saves the next rendered frame to a binary PPM file (only the game's own image).
    void requestCapture(std::string path) { capturePath_ = std::move(path); }

private:
    struct Buffer {
        VkBuffer handle = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
    };

    struct Image {
        VkImage handle = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;         // sampled: every mip and layer
        VkImageView storageView = VK_NULL_HANDLE;  // mip 0 as a storage image (cubes as 2D arrays), if storage
        uint32_t mips = 1, layers = 1;
    };
    struct ImageDesc {
        VkImageType type = VK_IMAGE_TYPE_2D;
        VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
        VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT;
        VkExtent3D extent{1, 1, 1};
        uint32_t layers = 1, mips = 1;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    };
    Image createImage(const ImageDesc& desc);
    void chooseMsaaSamples(AntiAliasing mode);
    void createShadowMap();
    void destroyShadowMap();
    void destroyPipelines();
    void savePipelineCache();
    void destroyImage(Image& image);

    struct GpuMesh {
        Buffer buffer;  // vertices followed by indices
        VkDeviceSize indexOffset = 0;
        uint32_t indexCount = 0;
        uint32_t shadowIndexCount = 0;  // indices drawn into the shadow maps (the first ones)
    };

    struct PendingCopy {
        Buffer staging;           // a one-off staging buffer to free after the copy, or empty (ring slot)
        VkBuffer src;
        VkDeviceSize srcOffset;
        VkBuffer dst;
        VkDeviceSize size;
        VkDeviceSize dstOffset = 0;
    };
    // Copies the parts, back to back, into dst at dstOffset (through the staging ring) before the next frame's
    // draws.
    struct UploadPart {
        const void* data;
        VkDeviceSize size;
    };
    void queueUpload(VkBuffer dst, VkDeviceSize dstOffset, std::initializer_list<UploadPart> parts);
    VkDeviceAddress addressOf(const Buffer& buffer) const;

    // Persistently mapped staging memory, one slot per submission in a ring. Slot (submitCount_ % N) is
    // filled by the uploads of the next submission. It was last read by submission submitCount_ - N, whose
    // fence the previous drawFrame already waited on (N = frames in flight + 1).
    static constexpr uint32_t kStagingSlots = kFramesInFlight + 1;
    static constexpr VkDeviceSize kStagingSlotSize = 8ull << 20;  // typical streaming frame uploads 0.5 MB
    struct StagingSlot {
        Buffer buffer;
        VkDeviceSize head = 0;
    };
    std::array<StagingSlot, kStagingSlots> staging_{};
    uint64_t submitCount_ = 0;

    struct Frame {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
        VkFence inFlight = VK_NULL_HANDLE;
        Buffer uniforms;
        Buffer uiVertices;  // host-visible, kMaxUiVertices
        uint32_t uiVertexCount = 0;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        std::vector<Buffer> garbage;  // destroyed once this frame's fence has signalled
        std::vector<TerrainHandle> freedTerrain;  // node table slots free again once this frame's fence has signalled
        bool timestampsWritten = false;
        // Terrain: this frame's candidate nodes (cull input), shadow draws, and the GPU's cull counters read back.
        Buffer terrainCandidates;  // host-visible, kMaxTerrainNodes slots
        Buffer shadowCommands;     // host-visible, kShadowCascades * kMaxShadowDraws indirect draws
        Buffer statsReadback;      // host-visible: a copy of terrainCounts_
        uint32_t candidateCount = 0;
        std::array<uint32_t, kShadowCascades> shadowCommandCount{};
        bool statsWritten = false;
        bool statsOcclusion = false;  // the stats are from a frame with the occlusion pass
        uint32_t precipCommandCount = 0;  // terrain draws into the precipitation occlusion map
        Buffer weatherProbe;          // host-visible: the weather at the camera (weather.comp, mode 1)
        bool probeWritten = false;
    };

    // Timestamps per frame slot: start, then after uploads, atmosphere, shadows, opaque + sky, water, clouds,
    // underwater, TAA, precipitation, tonemap.
    static constexpr uint32_t kTimestampsPerFrame = 11;
    void writeTimestamp(VkCommandBuffer cmd, uint32_t index);
    void readTimestamps(Frame& frame);

    Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VmaAllocationCreateFlags flags,
                        VmaPool pool = VK_NULL_HANDLE);
    void createMeshPool();
    void destroyBuffer(Buffer& buffer);
    void createFrames();
    void createLightingImages();
    void loadBlockTextures();
    void createScreenImages();
    void destroyScreenImages();
    void createDescriptors();
    void writeScreenDescriptors();
    void createPipelines();

    enum class Blend { Opaque, Premultiplied, Transmittance, Alpha };
    struct PipelineDesc {
        const char* vert;
        const char* frag = nullptr;             // null: depth only
        bool vertexInput = true;                // false: no vertex buffers (fullscreen triangle)
        bool positionOnly = false;              // only the position attribute (shadow casters)
        bool textured = false;                  // also the texture coordinate attribute (block meshes)
        bool ui = false;                        // UiVertex input instead of Vertex
        VkFormat colorFormat = VK_FORMAT_UNDEFINED;  // UNDEFINED: no colour attachment
        VkFormat depthFormat = VK_FORMAT_UNDEFINED;  // UNDEFINED: no depth attachment
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        bool depthWrite = true;
        VkCompareOp depthCompare = VK_COMPARE_OP_GREATER_OR_EQUAL;  // reversed-Z
        VkCullModeFlags cull = VK_CULL_MODE_BACK_BIT;
        Blend blend = Blend::Opaque;
        bool shadowBias = false;  // slope-scaled depth bias + depth clamp (shadow casters)
        bool alphaToCoverage = false;  // fragment alpha sets the MSAA sample mask (cut-out plants)
        int cutoutPass = -1;           // mesh.frag's CUTOUT_PASS specialisation (-1: not specialised)
        VkPipelineLayout layout = VK_NULL_HANDLE;  // default: pipelineLayout_
    };
    VkPipeline makePipeline(const PipelineDesc& desc);
    VkPipeline makeComputePipeline(const char* name, VkPipelineLayout layout = VK_NULL_HANDLE);

    void recordCommands(VkCommandBuffer cmd, uint32_t imageIndex, const FrameUniforms& uniforms,
                        VkDescriptorSet set, const FrameDrawLists& draws);
    void recordStaticGeneration(VkCommandBuffer cmd, VkDescriptorSet set);
    void recordShadows(VkCommandBuffer cmd, const FrameUniforms& uniforms, const FrameDrawLists& draws,
                       VkDescriptorSet set);
    void drawMeshes(VkCommandBuffer cmd, std::span<const DrawCmd> draws);

    // GPU-driven terrain.
    static constexpr uint32_t kMaxTerrainDraws = 32768;  // per list: early solid, early cut-out, late solid, late cut-out
    static constexpr uint32_t kTerrainCountsBytes = 32;  // the four lists' counts, faces, clusters tested, occluded
    static constexpr uint32_t kVisWords = 8;             // cluster visibility bits per node slot (terrain_cull.comp)
    static constexpr uint32_t kHizMaxLevels = 16;
    static constexpr uint32_t kMaxShadowDraws = 8192;    // per cascade
    static constexpr VkDeviceSize kTerrainNodeBytes = 96;
    // The shadow range's clusters, for the light-facing test in writeTerrainFrameData.
    struct ShadowCluster {
        uint32_t first, count;
        glm::vec3 axis;
        float cullBelow;  // skip when dot(axis, towards light) < this (-2: never, e.g. see-through leaves)
    };
    struct TerrainNode {
        Buffer buffer;  // corners, clusters, faces
        uint32_t shadowFirst = 0, shadowCount = 0;
        uint32_t faceCount = 0, clusterCount = 0;
        std::vector<ShadowCluster> shadowClusters;
    };
    void createTerrainResources();
    void destroyTerrainResources();
    void writeTerrainFrameData(Frame& frame, const FrameDrawLists& draws);
    enum class CullPass : uint32_t { All = 0, Early = 2, Late = 4 };  // terrain_cull.comp's flag bits
    void recordTerrainCull(VkCommandBuffer cmd, VkDescriptorSet set, CullPass pass);
    void drawTerrain(VkCommandBuffer cmd, VkDescriptorSet set, bool cutout, bool late);
    // Occlusion culling: the depth pyramid of what the early pass drew (hiz_depth.comp, hiz_reduce.comp).
    void createHiZImage();
    void destroyHiZImage();
    void writeHiZDescriptors();
    void recordHiZ(VkCommandBuffer cmd, VkImage depthImage, VkPipelineStageFlags2 writeStages, VkAccessFlags2 writes);
    bool occlusionCulling() const { return hizEnabled_; }
    std::vector<TerrainNode> terrainNodes_;
    std::vector<TerrainHandle> freeTerrainSlots_;
    std::vector<TerrainHandle> pendingFreedTerrain_;  // freed slots not yet attached to a submitted frame
    Buffer terrainTable_;     // device-local node table, kMaxTerrainNodes entries
    Buffer terrainIndices_;   // shared quad index pattern for kMaxClusterFaces faces
    Buffer terrainCommands_;  // GPU-written indirect draws: 4 lists of kMaxTerrainDraws (see kMaxTerrainDraws)
    Buffer terrainCounts_;    // kTerrainCountsBytes
    Buffer terrainVisibility_;  // kVisWords per node slot: which clusters the late pass found visible
    uint32_t cullFlags_ = 1;  // bit 0: normal cones
    bool hizEnabled_ = true;      // WORLDTHING_NO_HIZ turns occlusion culling off
    bool hizWanted_ = true;       // the last measured frame hid enough clusters
    bool hizThisFrame_ = false;   // this frame runs the occlusion pass (two-phase cull)
    uint32_t hizProbeCounter_ = 0;
    VkResolveModeFlagBits hizDepthResolve_ = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;  // MIN where supported: conservative
    Image hiz_;               // R32F, power-of-two size, full mip chain; layout GENERAL
    VkExtent2D hizExtent_{};
    std::array<VkImageView, kHizMaxLevels> hizLevelViews_{};
    VkDescriptorSetLayout hizSetLayout_ = VK_NULL_HANDLE;  // 0: depth source, 1: pyramid (sampled), 2: a level (storage)
    VkDescriptorPool hizPool_ = VK_NULL_HANDLE;
    std::array<std::array<VkDescriptorSet, kHizMaxLevels>, kFramesInFlight> hizSets_{};  // per frame's depth, per level
    VkPipelineLayout hizLayout_ = VK_NULL_HANDLE;
    VkPipeline hizDepthPipeline_ = VK_NULL_HANDLE;
    VkPipeline hizReducePipeline_ = VK_NULL_HANDLE;
    VkPipeline terrainPipeline_ = VK_NULL_HANDLE;        // solid terrain faces
    VkPipeline terrainCutoutPipeline_ = VK_NULL_HANDLE;  // leaves and plants: alpha-tested, alpha to coverage
    VkPipeline terrainShadowPipeline_ = VK_NULL_HANDLE;
    VkPipeline cullPipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout cullLayout_ = VK_NULL_HANDLE;           // set 0, the pyramid set + cull push constants
    VkPipelineLayout terrainShadowLayout_ = VK_NULL_HANDLE;  // set 0 + cascade matrix and node table

    VulkanContext& ctx_;
    Swapchain& swapchain_;

    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;         // set 0: frame uniforms + lighting textures
    VkDescriptorSetLayout screenSetLayout_ = VK_NULL_HANDLE;   // set 1: scene depth + HDR colour
    VkDescriptorSetLayout storageSetLayout_ = VK_NULL_HANDLE;  // set 2: storage images for compute
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> screenSets_{};  // one per frame's depth buffer
    VkDescriptorSet storageSet_ = VK_NULL_HANDLE;
    VkSampler nearestSampler_ = VK_NULL_HANDLE;
    VkSampler linearClampSampler_ = VK_NULL_HANDLE;
    VkSampler linearRepeatSampler_ = VK_NULL_HANDLE;
    VkSampler shadowSampler_ = VK_NULL_HANDLE;
    VkSampler blockSampler_ = VK_NULL_HANDLE;  // pixel-art magnification, mipmapped + anisotropic minification
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;  // graphics: sets 0 and 1 + DrawPush
    VkPipelineLayout computeLayout_ = VK_NULL_HANDLE;   // compute: sets 0, 1 and 2
    VkPipelineLayout shadowLayout_ = VK_NULL_HANDLE;    // shadow casters: a model-view-projection push only
    VkPipeline pipeline_ = VK_NULL_HANDLE;            // opaque meshes
    VkPipeline waterPipeline_ = VK_NULL_HANDLE;       // translucent water surface
    VkPipeline underwaterPipeline_ = VK_NULL_HANDLE;  // fullscreen underwater fog + light shafts
    VkPipeline skyPipeline_ = VK_NULL_HANDLE;         // sky behind the scene
    VkPipeline shadowPipeline_ = VK_NULL_HANDLE;      // depth-only shadow casters
    VkPipeline compositePipeline_ = VK_NULL_HANDLE;   // half-res clouds over the scene
    VkPipeline tonemapPipeline_ = VK_NULL_HANDLE;     // HDR -> swapchain
    VkPipeline uiPipeline_ = VK_NULL_HANDLE;          // HUD over the swapchain image

    struct ComputePipelines {
        VkPipeline transmittance, multiScatter, irradiance, coverage, detail, skyView, aerial, clouds, bloom, taa, shafts, weather,
            cloudsReconstruct, ocean;
    } compute_{};
    VkPipeline precipPipeline_ = VK_NULL_HANDLE;  // rain and snow particles (after TAA)
    VkPipeline hazePipeline_ = VK_NULL_HANDLE;    // rain, snow and fog haze (fullscreen)
    VkPipeline boltPipeline_ = VK_NULL_HANDLE;    // lightning bolts (after TAA, additive)
    VkPipeline sprayPipeline_ = VK_NULL_HANDLE;   // sea spray (after TAA, with the precipitation)
    Image precipOcclusion_;  // top-down depth (D32) of what rain and snow land on (precipVP)
    void recordPrecipOcclusion(VkCommandBuffer cmd, const FrameUniforms& uniforms, VkDescriptorSet set);
    void recordPrecipitation(VkCommandBuffer cmd, const FrameUniforms& uniforms, VkRenderingInfo rendering,
                             VkImageView target);

    // Lighting resources. One of each: frames are ordered on the queue, and barriers keep a frame from
    // overwriting what the previous one still reads.
    VkFormat hdrFormat_ = VK_FORMAT_R16G16B16A16_SFLOAT;
    Image transmittance_, multiScatter_, irradiance_, skyView_, skyViewMoon_, apScatter_, apTransmit_;
    Image coverage_, detail_;
    // Ocean detail (ocean_detail.comp): a tiling field of small waves, every mip written analytically, and the foam
    // it leaves (updated in place each frame).
    static constexpr uint32_t kOceanDetailSize = 256, kOceanDetailMips = 6;
    Image oceanDetail_, oceanFoam_;
    std::array<VkImageView, kOceanDetailMips> oceanMipViews_{};
    double oceanTime_ = -1.0;  // water time at the last update (foam decay)
    int waterQuality_ = 2;
    Image climate_, weather_, weather2_;  // cubemaps: static climate (uploaded), weather (weather.comp, planet frame)
    WeatherProbe weatherProbe_{};
    bool weatherReady_ = false;   // the weather cube has been computed at least once
    bool cloudsRanLast_ = false;  // last frame marched the clouds (else their history is stale)
    Image shadowMap_;
    uint32_t shadowMapSize_ = kShadowMapSize;
    AntiAliasing antiAliasing_ = AntiAliasing::Taa;
    VkPipelineCache pipelineCache_ = VK_NULL_HANDLE;  // kept on disk between runs (faster startup and AA changes)
    Image blockTextures_;  // 2D array, one layer per BlockTex
    std::array<VkImageView, kShadowCascades> shadowLayerViews_{};
    // Screen-sized. cloudColor_ / cloudDepth_ hold the clouds marched this frame (a quarter of the half-res
    // pixels: light + transmittance, and cloud distance + scene depth); clouds_reconstruct.comp turns them and
    // the other slot's history into this slot's cloudHist_ / cloudHistDist_ (half res), which the composite reads.
    Image hdr_, cloudColor_, cloudDepth_;
    // High water quality: the scene under the water (opaque + sky), copied before the water draws, for its screen-space
    // reflections and refraction. Without MSAA only (its targets are transient between the pass halves).
    Image sceneColorCopy_, sceneDepthCopy_;
    std::array<Image, kFramesInFlight> cloudHist_{}, cloudHistDist_{};
    VkExtent2D cloudNewExtent_{};
    // Bloom: half-res mip chain (bloom.comp), one storage view per mip. Fewer mips on tiny windows; unused
    // views repeat the last one so every descriptor stays valid.
    static constexpr uint32_t kBloomMips = 6;
    Image bloom_;
    std::array<VkImageView, kBloomMips> bloomMipViews_{};
    void recordBloom(VkCommandBuffer cmd);
    // MSAA (WORLDTHING_MSAA, default 4): the main pass (opaque, sky, water) draws into these and resolves into
    // hdr_ and the frame's depth buffer, which everything after it reads. Depth is per frame like the
    // swapchain's, so frames can overlap. Unused (null) with 1 sample.
    VkSampleCountFlagBits msaaSamples_ = VK_SAMPLE_COUNT_1_BIT;
    Image msaaColor_;
    // TAA (taa.comp): reads hdr_ and the other slot's history, writes this slot's history and resolved_, which
    // bloom, tonemap and the precipitation pass use instead of hdr_ (so nothing drawn after TAA reaches the
    // history). History is per frame slot: frame slot f writes taaHistory_[f] and reads taaHistory_[f ^ 1].
    bool taaEnabled_ = false;
    bool historyFresh_ = true;  // the history images hold nothing yet (new, or resized)
    std::array<Image, kFramesInFlight> taaHistory_{};
    Image resolved_;
    Image shafts_;  // half res: underwater light shafts (underwater_shafts.comp), a = view depth
    std::array<Image, kFramesInFlight> msaaDepth_{};
    VkExtent2D cloudExtent_{};
    bool staticReady_ = false;        // LUTs and cloud noise generated
    bool screenImagesFresh_ = false;  // screen-sized storage images still need their first layout

    // Device memory for mesh buffers, reserved up front: growing the default pool mid-game calls
    // vkAllocateMemory, which stalls the frame for milliseconds.
    static constexpr VkDeviceSize kMeshBlockSize = 64ull << 20;
    static constexpr size_t kMeshMinBlocks = 4;
    VmaPool meshPool_ = VK_NULL_HANDLE;
    std::vector<GpuMesh> meshes_;
    std::vector<MeshHandle> freeHandles_;
    std::vector<PendingCopy> pendingCopies_;
    std::vector<Buffer> pendingGarbage_;  // freed meshes not yet attached to a submitted frame

    std::array<Frame, kFramesInFlight> frames_{};
    uint32_t frameIndex_ = 0;

    VkQueryPool queryPool_ = VK_NULL_HANDLE;  // null when timestamps are unsupported
    double timestampPeriodMs_ = 0.0;
    FrameTimings timings_;

    std::string capturePath_;
    VkBuffer captureBuffer_ = VK_NULL_HANDLE;  // non-empty: copy this frame's image out and save it
    void writeCapture(const Buffer& buffer, VkExtent2D extent);
};
