#include "Renderer.h"

#include "Atmosphere.h"
#include "BlockTextures.h"
#include "Paths.h"
#include "Weather.h"


#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

std::vector<uint32_t> readSpirv(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Failed to open shader: " + path);
    const auto size = static_cast<size_t>(file.tellg());
    std::vector<uint32_t> code(size / sizeof(uint32_t));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(size));
    return code;
}

VkShaderModule loadShader(VkDevice device, const std::string& name) {
    const auto code = readSpirv(paths::shaderDir() + name);
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = code.size() * sizeof(uint32_t);
    info.pCode = code.data();
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(device, &info, nullptr, &module));
    return module;
}

struct Range {
    uint32_t baseMip = 0, mipCount = VK_REMAINING_MIP_LEVELS;
    uint32_t baseLayer = 0, layerCount = VK_REMAINING_ARRAY_LAYERS;
};

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                  VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                  VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
                  VkImageLayout oldLayout, VkImageLayout newLayout, Range range = {}) {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, range.baseMip, range.mipCount, range.baseLayer, range.layerCount};

    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

void memoryBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                   VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = srcStage;
    barrier.srcAccessMask = srcAccess;
    barrier.dstStageMask = dstStage;
    barrier.dstAccessMask = dstAccess;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

uint32_t groups(uint32_t size, uint32_t local) { return (size + local - 1) / local; }

// Sizes of the lighting images (match the constants in the shaders).
constexpr VkExtent3D kTransmittanceSize{256, 64, 1};
constexpr VkExtent3D kMultiScatterSize{32, 32, 1};
constexpr VkExtent3D kIrradianceSize{64, 16, 1};
constexpr VkExtent3D kSkyViewSize{192, 108, 1};
constexpr VkExtent3D kApSize{32, 32, 32};
constexpr uint32_t kCoverageSize = 1024;
constexpr VkExtent3D kDetailSize{64, 64, 64};
constexpr uint32_t kWeatherSize = 256;  // weather cubemap texels per face edge (~270 blocks at the cloud layer)

constexpr VkPipelineStageFlags2 kDepthStages =
    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

}  // namespace

Renderer::Renderer(VulkanContext& ctx, Swapchain& swapchain) : ctx_(ctx), swapchain_(swapchain) {
    // HDR target: packed float when it can be blended into, else half floats.
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(ctx_.physicalDevice, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &props);
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((props.optimalTilingFeatures & needed) == needed) hdrFormat_ = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    chooseMsaaSamples(antiAliasing_);

    // Pipeline cache from the last run (the driver ignores one from another GPU or driver version).
    {
        std::vector<char> data;
        if (std::ifstream in(settings::path().parent_path() / "pipelines.bin", std::ios::binary); in)
            data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        VkPipelineCacheCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        info.initialDataSize = data.size();
        info.pInitialData = data.empty() ? nullptr : data.data();
        if (vkCreatePipelineCache(ctx_.device, &info, nullptr, &pipelineCache_) != VK_SUCCESS) {
            info.initialDataSize = 0, info.pInitialData = nullptr;  // a corrupt file: start empty
            VK_CHECK(vkCreatePipelineCache(ctx_.device, &info, nullptr, &pipelineCache_));
        }
    }

    createMeshPool();
    createFrames();
    createTerrainResources();
    createLightingImages();
    loadBlockTextures();
    createDescriptors();
    createPipelines();
    onSwapchainRecreated();
}

Renderer::~Renderer() {
    vkDeviceWaitIdle(ctx_.device);
    for (Frame& f : frames_) {
        destroyBuffer(f.uniforms);
        destroyBuffer(f.uiVertices);
        destroyBuffer(f.weatherProbe);
        for (Buffer& b : f.garbage) destroyBuffer(b);
        vkDestroySemaphore(ctx_.device, f.imageAvailable, nullptr);
        vkDestroyFence(ctx_.device, f.inFlight, nullptr);
    }
    for (GpuMesh& m : meshes_)
        if (m.buffer.handle) destroyBuffer(m.buffer);
    destroyTerrainResources();
    for (PendingCopy& c : pendingCopies_)
        if (c.staging.handle) destroyBuffer(c.staging);
    for (StagingSlot& slot : staging_) destroyBuffer(slot.buffer);
    for (Buffer& b : pendingGarbage_) destroyBuffer(b);
    vmaDestroyPool(ctx_.allocator, meshPool_);

    destroyScreenImages();
    destroyShadowMap();
    for (Image* image : {&transmittance_, &multiScatter_, &irradiance_, &skyView_, &skyViewMoon_, &apScatter_,
                         &apTransmit_, &coverage_, &detail_, &climate_, &weather_, &weather2_, &precipOcclusion_,
                         &blockTextures_, &oceanDetail_, &oceanFoam_})
        destroyImage(*image);
    for (VkImageView v : oceanMipViews_)
        if (v) vkDestroyImageView(ctx_.device, v, nullptr);

    destroyPipelines();
    savePipelineCache();
    vkDestroyPipelineCache(ctx_.device, pipelineCache_, nullptr);
    vkDestroyDescriptorPool(ctx_.device, descriptorPool_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, setLayout_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, screenSetLayout_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, storageSetLayout_, nullptr);
    for (VkSampler s : {nearestSampler_, linearClampSampler_, linearRepeatSampler_, shadowSampler_, blockSampler_})
        vkDestroySampler(ctx_.device, s, nullptr);
    if (queryPool_) vkDestroyQueryPool(ctx_.device, queryPool_, nullptr);
    vkDestroyCommandPool(ctx_.device, commandPool_, nullptr);
}

// Every mesh buffer can be read through its device address too (terrain face records): one memory type for all.
static constexpr VkBufferUsageFlags kMeshUsage =
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

void Renderer::createMeshPool() {
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = 65536;
    bufferInfo.usage = kMeshUsage;
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    uint32_t memoryType = 0;
    VK_CHECK(vmaFindMemoryTypeIndexForBufferInfo(ctx_.allocator, &bufferInfo, &allocInfo, &memoryType));

    VmaPoolCreateInfo poolInfo{};
    poolInfo.memoryTypeIndex = memoryType;
    poolInfo.blockSize = kMeshBlockSize;
    poolInfo.minBlockCount = kMeshMinBlocks;  // allocated now, never freed below this
    VK_CHECK(vmaCreatePool(ctx_.allocator, &poolInfo, &meshPool_));
}

Renderer::Buffer Renderer::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                        VmaAllocationCreateFlags flags, VmaPool pool) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.flags = flags;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.pool = pool;

    Buffer buffer;
    VmaAllocationInfo result{};
    VK_CHECK(vmaCreateBuffer(ctx_.allocator, &info, &allocInfo, &buffer.handle, &buffer.allocation, &result));
    buffer.mapped = result.pMappedData;
    return buffer;
}

void Renderer::destroyBuffer(Buffer& buffer) {
    vmaDestroyBuffer(ctx_.allocator, buffer.handle, buffer.allocation);
    buffer = {};
}

// Anti-aliasing: the setting, unless WORLDTHING_AA = taa, msaa or off overrides it. WORLDTHING_MSAA = 1, 2, 4 or 8
// samples (default 4 under msaa; setting it alone picks msaa). Sample counts are lowered to what the GPU supports
// for both the colour and the depth target. TAA draws single-sampled.
void Renderer::chooseMsaaSamples(AntiAliasing setting) {
    const char* msaaEnv = std::getenv("WORLDTHING_MSAA");
    const char* aaEnv = std::getenv("WORLDTHING_AA");
    bool taa = setting == AntiAliasing::Taa;
    int requested = setting == AntiAliasing::Msaa2 ? 2 : setting == AntiAliasing::Msaa4 ? 4 : 1;
    if (aaEnv || msaaEnv) {
        const std::string mode = aaEnv ? aaEnv : "msaa";
        taa = mode == "taa";
        requested = mode == "msaa" ? (msaaEnv ? std::max(1, std::atoi(msaaEnv)) : 4) : 1;
    }
    taaEnabled_ = taa;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(ctx_.physicalDevice, &props);
    const VkSampleCountFlags supported =
        props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    msaaSamples_ = VK_SAMPLE_COUNT_1_BIT;
    for (int n = 2; n <= std::min(requested, 8); n *= 2)
        if (supported & static_cast<VkSampleCountFlags>(n)) msaaSamples_ = static_cast<VkSampleCountFlagBits>(n);

    // The occlusion pyramid's source: the farthest sample of each pixel (MIN, reversed-Z) is conservative.
    VkPhysicalDeviceDepthStencilResolveProperties resolve{};
    resolve.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &resolve;
    vkGetPhysicalDeviceProperties2(ctx_.physicalDevice, &props2);
    if (resolve.supportedDepthResolveModes & VK_RESOLVE_MODE_MIN_BIT) hizDepthResolve_ = VK_RESOLVE_MODE_MIN_BIT;
}

Renderer::Image Renderer::createImage(const ImageDesc& desc) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.flags = desc.viewType == VK_IMAGE_VIEW_TYPE_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.imageType = desc.type;
    info.format = desc.format;
    info.extent = desc.extent;
    info.mipLevels = desc.mips;
    info.arrayLayers = desc.layers;
    info.samples = desc.samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = desc.usage;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    Image image;
    image.mips = desc.mips;
    image.layers = desc.layers;
    VK_CHECK(vmaCreateImage(ctx_.allocator, &info, &allocInfo, &image.handle, &image.allocation, nullptr));

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = image.handle;
    view.viewType = desc.viewType;
    view.format = desc.format;
    view.subresourceRange = {desc.aspect, 0, desc.mips, 0, desc.layers};
    VK_CHECK(vkCreateImageView(ctx_.device, &view, nullptr, &image.view));

    if (desc.usage & VK_IMAGE_USAGE_STORAGE_BIT) {
        if (desc.viewType == VK_IMAGE_VIEW_TYPE_CUBE) view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.subresourceRange.levelCount = 1;
        VK_CHECK(vkCreateImageView(ctx_.device, &view, nullptr, &image.storageView));
    }
    return image;
}

void Renderer::destroyImage(Image& image) {
    if (image.storageView) vkDestroyImageView(ctx_.device, image.storageView, nullptr);
    if (image.view) vkDestroyImageView(ctx_.device, image.view, nullptr);
    if (image.handle) vmaDestroyImage(ctx_.allocator, image.handle, image.allocation);
    image = {};
}

void Renderer::createFrames() {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = ctx_.queueFamily;
    VK_CHECK(vkCreateCommandPool(ctx_.device, &poolInfo, nullptr, &commandPool_));

    VkCommandBufferAllocateInfo cmdInfo{};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdInfo.commandPool = commandPool_;
    cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdInfo.commandBufferCount = 1;

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    // GPU timestamps, when the queue family supports them.
    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx_.physicalDevice, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(ctx_.physicalDevice, &familyCount, families.data());
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(ctx_.physicalDevice, &props);
    if (families[ctx_.queueFamily].timestampValidBits > 0 && props.limits.timestampPeriod > 0.0f) {
        VkQueryPoolCreateInfo queryInfo{};
        queryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        queryInfo.queryCount = kTimestampsPerFrame * kFramesInFlight;
        VK_CHECK(vkCreateQueryPool(ctx_.device, &queryInfo, nullptr, &queryPool_));
        timestampPeriodMs_ = props.limits.timestampPeriod * 1e-6;
    }

    for (StagingSlot& slot : staging_)
        slot.buffer = createBuffer(kStagingSlotSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                   VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                       VMA_ALLOCATION_CREATE_MAPPED_BIT);

    for (Frame& f : frames_) {
        VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &cmdInfo, &f.cmd));
        VK_CHECK(vkCreateSemaphore(ctx_.device, &semInfo, nullptr, &f.imageAvailable));
        VK_CHECK(vkCreateFence(ctx_.device, &fenceInfo, nullptr, &f.inFlight));
        // Persistently mapped; lands in host-visible VRAM when available (ReBAR).
        f.uniforms = createBuffer(sizeof(FrameUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                  VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                      VMA_ALLOCATION_CREATE_MAPPED_BIT);
        f.uiVertices = createBuffer(kMaxUiVertices * sizeof(UiVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                        VMA_ALLOCATION_CREATE_MAPPED_BIT);
        f.weatherProbe = createBuffer(sizeof(WeatherProbe), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                      VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
}

void Renderer::createLightingImages() {
    transmittance_ = createImage({.extent = kTransmittanceSize});
    multiScatter_ = createImage({.extent = kMultiScatterSize});
    irradiance_ = createImage({.extent = kIrradianceSize});
    skyView_ = createImage({.extent = kSkyViewSize});
    skyViewMoon_ = createImage({.extent = kSkyViewSize});
    apScatter_ = createImage({.type = VK_IMAGE_TYPE_3D, .viewType = VK_IMAGE_VIEW_TYPE_3D, .extent = kApSize});
    apTransmit_ = createImage({.type = VK_IMAGE_TYPE_3D, .viewType = VK_IMAGE_VIEW_TYPE_3D, .extent = kApSize});

    uint32_t coverageMips = 1;
    while ((kCoverageSize >> coverageMips) > 0) ++coverageMips;
    coverage_ = createImage({.viewType = VK_IMAGE_VIEW_TYPE_CUBE,
                             .format = VK_FORMAT_R8G8B8A8_UNORM,
                             .extent = {kCoverageSize, kCoverageSize, 1},
                             .layers = 6,
                             .mips = coverageMips,
                             .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT});
    // Weather: the climate (uploaded by setClimate; zeros until then) and the weather computed from it.
    climate_ = createImage({.viewType = VK_IMAGE_VIEW_TYPE_CUBE,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {uint32_t(Weather::kClimateSize), uint32_t(Weather::kClimateSize), 1},
                            .layers = 6,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT});
    setClimate(std::vector<uint8_t>(size_t(6) * Weather::kClimateSize * Weather::kClimateSize * 4, 0));
    weather_ = createImage({.viewType = VK_IMAGE_VIEW_TYPE_CUBE,
                            .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {kWeatherSize, kWeatherSize, 1},
                            .layers = 6});
    weather2_ = createImage({.viewType = VK_IMAGE_VIEW_TYPE_CUBE,
                             .format = VK_FORMAT_R8G8B8A8_UNORM,
                             .extent = {kWeatherSize, kWeatherSize, 1},
                             .layers = 6});
    // Ocean detail waves (every mip is a storage target) and the foam they leave.
    oceanDetail_ = createImage({.extent = {kOceanDetailSize, kOceanDetailSize, 1}, .mips = kOceanDetailMips});
    for (uint32_t m = 0; m < kOceanDetailMips; ++m) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = oceanDetail_.handle;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, m, 1, 0, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &view, nullptr, &oceanMipViews_[m]));
    }
    oceanFoam_ = createImage({.format = VK_FORMAT_R32_SFLOAT,  // a core storage format (R16 is optional)
                              .extent = {kOceanDetailSize, kOceanDetailSize, 1},
                              .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_DST_BIT});
    detail_ = createImage({.type = VK_IMAGE_TYPE_3D,
                           .viewType = VK_IMAGE_VIEW_TYPE_3D,
                           .format = VK_FORMAT_R8G8B8A8_UNORM,
                           .extent = kDetailSize});

    precipOcclusion_ = createImage({.format = VK_FORMAT_D32_SFLOAT,
                                    .extent = {kPrecipOcclusionSize, kPrecipOcclusionSize, 1},
                                    .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                    .aspect = VK_IMAGE_ASPECT_DEPTH_BIT});
    createShadowMap();
}

void Renderer::createShadowMap() {
    shadowMap_ = createImage({.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                              .format = VK_FORMAT_D32_SFLOAT,
                              .extent = {shadowMapSize_, shadowMapSize_, 1},
                              .layers = kShadowCascades,
                              .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              .aspect = VK_IMAGE_ASPECT_DEPTH_BIT});
    for (int i = 0; i < kShadowCascades; ++i) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = shadowMap_.handle;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_D32_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, static_cast<uint32_t>(i), 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &view, nullptr, &shadowLayerViews_[i]));
    }
}

void Renderer::destroyShadowMap() {
    for (VkImageView& v : shadowLayerViews_) {
        vkDestroyImageView(ctx_.device, v, nullptr);
        v = VK_NULL_HANDLE;
    }
    destroyImage(shadowMap_);
}

void Renderer::setShadowMapSize(uint32_t size) {
    if (size == shadowMapSize_) return;
    vkDeviceWaitIdle(ctx_.device);
    destroyShadowMap();
    shadowMapSize_ = size;
    createShadowMap();

    // Into the layout the frames expect between shadow passes (recordShadows' first barrier starts from it).
    VkCommandBufferAllocateInfo cmdInfo{};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdInfo.commandPool = commandPool_;
    cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdInfo.commandBufferCount = 1;
    VkCommandBuffer cmd;
    VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &cmdInfo, &cmd));
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    imageBarrier(cmd, shadowMap_.handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_NONE, 0,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
    VK_CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    VK_CHECK(vkQueueSubmit(ctx_.queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(ctx_.queue));
    vkFreeCommandBuffers(ctx_.device, commandPool_, 1, &cmd);

    // Rebind it in every frame's set 0 (binding 9).
    for (Frame& f : frames_) {
        const VkDescriptorImageInfo image{shadowSampler_, shadowMap_.view, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = f.descriptorSet;
        write.dstBinding = 9;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
    }
}

void Renderer::setAntiAliasing(AntiAliasing mode) {
    if (mode == antiAliasing_) return;
    antiAliasing_ = mode;
    const VkSampleCountFlagBits oldSamples = msaaSamples_;
    const bool oldTaa = taaEnabled_;
    chooseMsaaSamples(mode);
    if (msaaSamples_ == oldSamples && taaEnabled_ == oldTaa) return;  // e.g. an environment override
    vkDeviceWaitIdle(ctx_.device);
    destroyPipelines();
    createPipelines();
    onSwapchainRecreated();  // screen images (MSAA targets, TAA history) and their descriptors
}

void Renderer::destroyPipelines() {
    for (VkPipeline p : {terrainPipeline_, terrainCutoutPipeline_, terrainShadowPipeline_, cullPipeline_,
                         hizDepthPipeline_, hizReducePipeline_, pipeline_, waterPipeline_, underwaterPipeline_,
                         skyPipeline_, shadowPipeline_, compositePipeline_, tonemapPipeline_, uiPipeline_,
                         compute_.transmittance, compute_.multiScatter, compute_.irradiance, compute_.coverage,
                         compute_.detail, compute_.skyView, compute_.aerial, compute_.clouds, compute_.bloom,
                         compute_.taa, compute_.shafts, compute_.weather, compute_.cloudsReconstruct, compute_.ocean,
                         precipPipeline_, hazePipeline_, boltPipeline_, sprayPipeline_})
        vkDestroyPipeline(ctx_.device, p, nullptr);
    for (VkPipelineLayout l : {cullLayout_, hizLayout_, terrainShadowLayout_, pipelineLayout_, computeLayout_,
                               shadowLayout_})
        vkDestroyPipelineLayout(ctx_.device, l, nullptr);
}

void Renderer::savePipelineCache() {
    size_t size = 0;
    if (vkGetPipelineCacheData(ctx_.device, pipelineCache_, &size, nullptr) != VK_SUCCESS || size == 0) return;
    std::vector<char> data(size);
    if (vkGetPipelineCacheData(ctx_.device, pipelineCache_, &size, data.data()) != VK_SUCCESS) return;
    const std::filesystem::path path = settings::path().parent_path() / "pipelines.bin";
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(data.data(), static_cast<std::streamsize>(size));
}

void Renderer::setClimate(const std::vector<uint8_t>& texels) {
    const uint32_t n = Weather::kClimateSize;
    if (texels.size() != size_t(6) * n * n * 4) throw std::runtime_error("setClimate: wrong texel count");
    Buffer staging = createBuffer(texels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    std::memcpy(staging.mapped, texels.data(), texels.size());
    vmaFlushAllocation(ctx_.allocator, staging.allocation, 0, VK_WHOLE_SIZE);
    // One-off upload, with the device idle (startup).
    vkDeviceWaitIdle(ctx_.device);
    VkCommandBufferAllocateInfo cmdInfo{};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdInfo.commandPool = commandPool_;
    cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdInfo.commandBufferCount = 1;
    VkCommandBuffer cmd;
    VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &cmdInfo, &cmd));
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    imageBarrier(cmd, climate_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
    region.imageExtent = {n, n, 1};
    vkCmdCopyBufferToImage(cmd, staging.handle, climate_.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    imageBarrier(cmd, climate_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VK_CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    VK_CHECK(vkQueueSubmit(ctx_.queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(ctx_.queue));
    vkFreeCommandBuffers(ctx_.device, commandPool_, 1, &cmd);
    destroyBuffer(staging);
    weatherReady_ = false;  // recompute the weather from the new climate
}

// Loads textures/blocks/*.png into a mipmapped sRGB array (one layer per BlockTex) and uploads it.
// Alpha is the tint mask (see loadBlockTextureTexels).
void Renderer::loadBlockTextures() {
    constexpr int kSize = kBlockTexSize;
    constexpr uint32_t kMips = kBlockTexMips;
    const std::vector<BlockTexTexels> texels = loadBlockTextureTexels();
    const auto layers = static_cast<uint32_t>(texels.size());

    auto toSrgb = [](float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        return static_cast<uint8_t>(std::lround(s * 255.0f));
    };

    std::vector<uint8_t> bytes;
    std::vector<VkBufferImageCopy> regions;
    for (uint32_t layer = 0; layer < layers; ++layer) {
        // Mip 0 in linear colour (a = tint mask), then box-filtered down.
        std::vector<glm::vec4> mip(texels[layer].begin(), texels[layer].end());
        // Cut-out layers (alpha-tested at 0.5): box filtering lowers the alpha of thin details below the threshold,
        // so plants would thin out and vanish with distance. Each mip's alpha is scaled to keep mip 0's coverage.
        const bool cutout = kBlockTexFiles[layer].tint == BlockTexFile::Tint::Cutout;
        auto coverage = [](const std::vector<glm::vec4>& m, float scale) {
            float n = 0.0f;
            for (const glm::vec4& p : m) n += p.a * scale >= 0.5f ? 1.0f : 0.0f;
            return n / static_cast<float>(m.size());
        };
        const float coverage0 = coverage(mip, 1.0f);
        for (uint32_t level = 0, size = kSize; level < kMips; ++level, size /= 2) {
            if (level > 0) {
                std::vector<glm::vec4> next(size * size);
                for (uint32_t y = 0; y < size; ++y)
                    for (uint32_t x = 0; x < size; ++x) {
                        const uint32_t s = size * 2;
                        next[y * size + x] = (mip[(2 * y) * s + 2 * x] + mip[(2 * y) * s + 2 * x + 1] +
                                              mip[(2 * y + 1) * s + 2 * x] + mip[(2 * y + 1) * s + 2 * x + 1]) * 0.25f;
                    }
                mip = std::move(next);
            }
            VkBufferImageCopy region{};
            region.bufferOffset = bytes.size();
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1};
            region.imageExtent = {size, size, 1};
            regions.push_back(region);
            float alphaScale = 1.0f;
            if (cutout && level > 0) {
                float lo = 1.0f, hi = 16.0f;
                for (int step = 0; step < 16; ++step) {
                    const float mid = 0.5f * (lo + hi);
                    (coverage(mip, mid) < coverage0 ? lo : hi) = mid;
                }
                alphaScale = hi;
            }
            for (const glm::vec4& p : mip)
                bytes.insert(bytes.end(), {toSrgb(p.r), toSrgb(p.g), toSrgb(p.b),
                                           static_cast<uint8_t>(std::lround(std::clamp(p.a * alphaScale, 0.0f, 1.0f) * 255.0f))});
        }
    }

    blockTextures_ = createImage({.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                  .format = VK_FORMAT_R8G8B8A8_SRGB,
                                  .extent = {kSize, kSize, 1},
                                  .layers = layers,
                                  .mips = kMips,
                                  .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT});

    Buffer staging = createBuffer(bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    std::memcpy(staging.mapped, bytes.data(), bytes.size());
    vmaFlushAllocation(ctx_.allocator, staging.allocation, 0, VK_WHOLE_SIZE);

    // One-off upload at startup.
    VkCommandBufferAllocateInfo cmdInfo{};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdInfo.commandPool = commandPool_;
    cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdInfo.commandBufferCount = 1;
    VkCommandBuffer cmd;
    VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &cmdInfo, &cmd));
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    imageBarrier(cmd, blockTextures_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                 VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cmd, staging.handle, blockTextures_.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           static_cast<uint32_t>(regions.size()), regions.data());
    imageBarrier(cmd, blockTextures_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VK_CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    VK_CHECK(vkQueueSubmit(ctx_.queue, 1, &submit, VK_NULL_HANDLE));
    VK_CHECK(vkQueueWaitIdle(ctx_.queue));
    vkFreeCommandBuffers(ctx_.device, commandPool_, 1, &cmd);
    destroyBuffer(staging);

    // Nearest when magnified keeps the pixel-art look up close; mipmaps + anisotropy keep distant ground
    // from shimmering.
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(ctx_.physicalDevice, &props);
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = VK_FILTER_NEAREST;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.maxLod = VK_LOD_CLAMP_NONE;
    info.anisotropyEnable = ctx_.samplerAnisotropy ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = std::min(16.0f, props.limits.maxSamplerAnisotropy);
    VK_CHECK(vkCreateSampler(ctx_.device, &info, nullptr, &blockSampler_));
}

void Renderer::createScreenImages() {
    const VkExtent2D e = swapchain_.extent;
    hdr_ = createImage({.format = hdrFormat_,
                        .extent = {e.width, e.height, 1},
                        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT});
    sceneColorCopy_ = createImage({.format = hdrFormat_,
                                   .extent = {e.width, e.height, 1},
                                   .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT});
    sceneDepthCopy_ = createImage({.format = Swapchain::depthFormat,
                                   .extent = {e.width, e.height, 1},
                                   .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                   .aspect = VK_IMAGE_ASPECT_DEPTH_BIT});
    if (msaaSamples_ != VK_SAMPLE_COUNT_1_BIT) {
        // Kept between the two halves of the main pass (occlusion culling builds its depth pyramid in between),
        // then resolved. Transient when there is only one half.
        const VkImageUsageFlags transient = hizEnabled_ ? 0 : VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        msaaColor_ = createImage({.format = hdrFormat_,
                                  .extent = {e.width, e.height, 1},
                                  .samples = msaaSamples_,
                                  .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | transient});
        for (Image& depth : msaaDepth_)
            depth = createImage({.format = Swapchain::depthFormat,
                                 .extent = {e.width, e.height, 1},
                                 .samples = msaaSamples_,
                                 .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | transient,
                                 .aspect = VK_IMAGE_ASPECT_DEPTH_BIT});
    }
    // TAA history and output. Made even without TAA (small next to everything else) so the descriptors stay valid.
    for (Image& h : taaHistory_) h = createImage({.extent = {e.width, e.height, 1}});
    resolved_ = createImage({.extent = {e.width, e.height, 1},
                             .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT});
    historyFresh_ = true;
    cloudExtent_ = {(e.width + 1) / 2, (e.height + 1) / 2};
    cloudNewExtent_ = {(cloudExtent_.width + 1) / 2, (cloudExtent_.height + 1) / 2};
    cloudColor_ = createImage({.extent = {cloudNewExtent_.width, cloudNewExtent_.height, 1}});
    cloudDepth_ = createImage({.format = VK_FORMAT_R32G32_SFLOAT, .extent = {cloudNewExtent_.width, cloudNewExtent_.height, 1}});
    for (Image& h : cloudHist_) h = createImage({.extent = {cloudExtent_.width, cloudExtent_.height, 1}});
    for (Image& h : cloudHistDist_)
        h = createImage({.format = VK_FORMAT_R32G32_SFLOAT, .extent = {cloudExtent_.width, cloudExtent_.height, 1}});
    shafts_ = createImage({.extent = {cloudExtent_.width, cloudExtent_.height, 1}});

    uint32_t bloomMips = 1;
    while (bloomMips < kBloomMips && std::min(cloudExtent_.width, cloudExtent_.height) >> bloomMips >= 2) ++bloomMips;
    bloom_ = createImage({.extent = {cloudExtent_.width, cloudExtent_.height, 1}, .mips = bloomMips});
    for (uint32_t m = 0; m < kBloomMips; ++m) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = bloom_.handle;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, std::min(m, bloomMips - 1), 1, 0, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &view, nullptr, &bloomMipViews_[m]));
    }
    createHiZImage();
    screenImagesFresh_ = true;
}

// Power-of-two sizes no bigger than the screen (each level exactly halves the one before), down to 1x1.
void Renderer::createHiZImage() {
    auto floorPow2 = [](uint32_t v) { return v ? 1u << (31 - std::countl_zero(v)) : 1u; };
    hizExtent_ = {floorPow2(swapchain_.extent.width), floorPow2(swapchain_.extent.height)};
    const uint32_t levels =
        std::min<uint32_t>(32 - std::countl_zero(std::max(hizExtent_.width, hizExtent_.height)), kHizMaxLevels);
    hiz_ = createImage({.format = VK_FORMAT_R32_SFLOAT, .extent = {hizExtent_.width, hizExtent_.height, 1}, .mips = levels});
    for (uint32_t l = 0; l < kHizMaxLevels; ++l) {
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = hiz_.handle;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R32_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, std::min(l, levels - 1), 1, 0, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &view, nullptr, &hizLevelViews_[l]));
    }
}

void Renderer::destroyHiZImage() {
    for (VkImageView& v : hizLevelViews_) {
        if (v) vkDestroyImageView(ctx_.device, v, nullptr);
        v = VK_NULL_HANDLE;
    }
    destroyImage(hiz_);
}

void Renderer::writeHiZDescriptors() {
    std::vector<VkDescriptorImageInfo> infos;
    infos.reserve(3 * kFramesInFlight * kHizMaxLevels);  // writes point into it: it must never reallocate
    std::vector<VkWriteDescriptorSet> writes;
    auto add = [&](VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkDescriptorImageInfo info) {
        infos.push_back(info);
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = type;
        write.pImageInfo = &infos.back();
        writes.push_back(write);
    };
    for (uint32_t f = 0; f < kFramesInFlight; ++f) {
        // The frame's single-sampled depth (under MSAA, the early half's resolve), in depth read-only layout.
        const VkImageView depth = swapchain_.depthViews[f];
        for (uint32_t l = 0; l < kHizMaxLevels; ++l) {
            const VkDescriptorSet set = hizSets_[f][l];
            add(set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                {nearestSampler_, depth, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL});
            add(set, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, {nearestSampler_, hiz_.view, VK_IMAGE_LAYOUT_GENERAL});
            add(set, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, hizLevelViews_[l], VK_IMAGE_LAYOUT_GENERAL});
        }
    }
    vkUpdateDescriptorSets(ctx_.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void Renderer::destroyScreenImages() {
    destroyImage(hdr_);
    destroyImage(msaaColor_);
    for (Image& depth : msaaDepth_) destroyImage(depth);
    destroyImage(sceneColorCopy_);
    destroyImage(sceneDepthCopy_);
    destroyImage(cloudColor_);
    destroyImage(cloudDepth_);
    for (Image& h : taaHistory_) destroyImage(h);
    destroyImage(resolved_);
    destroyImage(shafts_);
    for (Image& h : cloudHist_) destroyImage(h);
    for (Image& h : cloudHistDist_) destroyImage(h);
    for (VkImageView& v : bloomMipViews_) {
        if (v) vkDestroyImageView(ctx_.device, v, nullptr);
        v = VK_NULL_HANDLE;
    }
    destroyImage(bloom_);
    destroyHiZImage();
}

void Renderer::createDescriptors() {
    constexpr VkShaderStageFlags kAll = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr uint32_t kSet0Bindings = 29, kSet1Bindings = 3, kSet2Bindings = 34;
    static_assert(11 + kBloomMips <= 17, "bloom mips overlap the TAA storage bindings");

    auto makeLayout = [&](uint32_t count, VkDescriptorType type0, VkDescriptorType rest, VkShaderStageFlags stages) {
        std::vector<VkDescriptorSetLayoutBinding> bindings(count);
        for (uint32_t b = 0; b < count; ++b)
            bindings[b] = {b, b == 0 ? type0 : rest, 1, stages, nullptr};
        VkDescriptorSetLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        info.bindingCount = count;
        info.pBindings = bindings.data();
        VkDescriptorSetLayout layout;
        VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &info, nullptr, &layout));
        return layout;
    };
    setLayout_ = makeLayout(kSet0Bindings, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kAll);
    screenSetLayout_ = makeLayout(kSet1Bindings, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                  VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT);
    storageSetLayout_ = makeLayout(kSet2Bindings, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                   VK_SHADER_STAGE_COMPUTE_BIT);

    const VkDescriptorPoolSize poolSizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight * (kSet0Bindings - 1 + kSet1Bindings)},  // see below
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSet2Bindings},
    };
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kFramesInFlight * 2 + 1;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &poolInfo, nullptr, &descriptorPool_));

    auto allocate = [&](VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        info.descriptorPool = descriptorPool_;
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        VkDescriptorSet set;
        VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &info, &set));
        return set;
    };
    for (Frame& f : frames_) f.descriptorSet = allocate(setLayout_);
    for (VkDescriptorSet& s : screenSets_) s = allocate(screenSetLayout_);
    storageSet_ = allocate(storageSetLayout_);

    auto makeSampler = [&](VkFilter filter, VkSamplerAddressMode address, bool compare) {
        VkSamplerCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        info.magFilter = filter;
        info.minFilter = filter;
        info.mipmapMode = filter == VK_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU = info.addressModeV = info.addressModeW = address;
        info.maxLod = VK_LOD_CLAMP_NONE;
        info.compareEnable = compare ? VK_TRUE : VK_FALSE;
        info.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;  // lit when the receiver is no further from the sun
        VkSampler sampler;
        VK_CHECK(vkCreateSampler(ctx_.device, &info, nullptr, &sampler));
        return sampler;
    };
    nearestSampler_ = makeSampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, false);
    linearClampSampler_ = makeSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, false);
    linearRepeatSampler_ = makeSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT, false);
    shadowSampler_ = makeSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, true);

    // Set 0: the per-frame uniforms plus the lighting images that never change. The screen-sized cloud
    // images (bindings 10, 11) are written in writeScreenDescriptors.
    struct Tex { uint32_t binding; VkSampler sampler; VkImageView view; VkImageLayout layout; };
    const Tex textures[] = {
        {1, linearClampSampler_, transmittance_.view, VK_IMAGE_LAYOUT_GENERAL},
        {2, linearClampSampler_, multiScatter_.view, VK_IMAGE_LAYOUT_GENERAL},
        {3, linearClampSampler_, skyView_.view, VK_IMAGE_LAYOUT_GENERAL},
        {4, linearClampSampler_, apScatter_.view, VK_IMAGE_LAYOUT_GENERAL},
        {5, linearClampSampler_, apTransmit_.view, VK_IMAGE_LAYOUT_GENERAL},
        {6, linearClampSampler_, irradiance_.view, VK_IMAGE_LAYOUT_GENERAL},
        {7, linearClampSampler_, coverage_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {8, linearRepeatSampler_, detail_.view, VK_IMAGE_LAYOUT_GENERAL},
        {9, shadowSampler_, shadowMap_.view, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL},
        {12, blockSampler_, blockTextures_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {13, linearClampSampler_, skyViewMoon_.view, VK_IMAGE_LAYOUT_GENERAL},
        {17, linearClampSampler_, climate_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {18, linearClampSampler_, weather_.view, VK_IMAGE_LAYOUT_GENERAL},
        {23, nearestSampler_, precipOcclusion_.view, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL},
        {24, linearClampSampler_, weather2_.view, VK_IMAGE_LAYOUT_GENERAL},
        {25, linearRepeatSampler_, oceanDetail_.view, VK_IMAGE_LAYOUT_GENERAL},
        {26, linearRepeatSampler_, oceanFoam_.view, VK_IMAGE_LAYOUT_GENERAL},
    };
    for (Frame& f : frames_) {
        VkDescriptorBufferInfo bufferInfo{f.uniforms.handle, 0, sizeof(FrameUniforms)};
        std::vector<VkDescriptorImageInfo> infos;
        infos.reserve(std::size(textures));
        std::vector<VkWriteDescriptorSet> writes;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = f.descriptorSet;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &bufferInfo;
        writes.push_back(write);
        for (const Tex& t : textures) {
            infos.push_back({t.sampler, t.view, t.layout});
            write.dstBinding = t.binding;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pBufferInfo = nullptr;
            write.pImageInfo = &infos.back();
            writes.push_back(write);
        }
        vkUpdateDescriptorSets(ctx_.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }

    // Set 2: storage views of the images the compute passes write (cloud and bloom images:
    // writeScreenDescriptors).
    const std::pair<uint32_t, VkImageView> storage[] = {
        {0, transmittance_.storageView}, {1, multiScatter_.storageView}, {2, irradiance_.storageView},
        {3, skyView_.storageView},       {4, apScatter_.storageView},    {5, apTransmit_.storageView},
        {6, coverage_.storageView},      {7, detail_.storageView},       {10, skyViewMoon_.storageView},
        {21, weather_.storageView},      {26, weather2_.storageView},    {27, oceanMipViews_[0]},
        {28, oceanMipViews_[1]},         {29, oceanMipViews_[2]},        {30, oceanMipViews_[3]},
        {31, oceanMipViews_[4]},         {32, oceanMipViews_[5]},        {33, oceanFoam_.storageView}};
    std::vector<VkDescriptorImageInfo> infos;
    infos.reserve(std::size(storage));
    std::vector<VkWriteDescriptorSet> writes;
    for (const auto& [binding, view] : storage) {
        infos.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = storageSet_;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &infos.back();
        writes.push_back(write);
    }
    vkUpdateDescriptorSets(ctx_.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void Renderer::writeScreenDescriptors() {
    std::vector<VkDescriptorImageInfo> infos;
    infos.reserve(32 * kFramesInFlight + 32 + kBloomMips);  // writes point into it: it must never reallocate
    std::vector<VkWriteDescriptorSet> writes;
    auto add = [&](VkDescriptorSet set, uint32_t binding, VkDescriptorType type, VkDescriptorImageInfo info) {
        infos.push_back(info);
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = type;
        write.pImageInfo = &infos.back();
        writes.push_back(write);
    };
    constexpr auto kSampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    for (uint32_t f = 0; f < kFramesInFlight; ++f) {
        // Clouds: this slot's reconstruction (composite), the quarter marched this frame, the other slot's history.
        add(frames_[f].descriptorSet, 10, kSampled, {linearClampSampler_, cloudHist_[f].view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 27, kSampled,
            {linearClampSampler_, sceneColorCopy_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        add(frames_[f].descriptorSet, 28, kSampled,
            {nearestSampler_, sceneDepthCopy_.view, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL});
        add(frames_[f].descriptorSet, 11, kSampled, {nearestSampler_, cloudHistDist_[f].view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 19, kSampled, {nearestSampler_, cloudColor_.view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 20, kSampled, {nearestSampler_, cloudDepth_.view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 21, kSampled, {linearClampSampler_, cloudHist_[f ^ 1].view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 22, kSampled, {nearestSampler_, cloudHistDist_[f ^ 1].view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 14, kSampled, {linearClampSampler_, bloom_.view, VK_IMAGE_LAYOUT_GENERAL});
        add(screenSets_[f], 0, kSampled, {nearestSampler_, swapchain_.depthViews[f], VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL});
        // Binding 1: what post-processing reads (TAA's output when on); binding 2: the raw frame (TAA's input).
        add(screenSets_[f], 1, kSampled,
            taaEnabled_ ? VkDescriptorImageInfo{nearestSampler_, resolved_.view, VK_IMAGE_LAYOUT_GENERAL}
                        : VkDescriptorImageInfo{nearestSampler_, hdr_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        add(screenSets_[f], 2, kSampled, {nearestSampler_, hdr_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        add(frames_[f].descriptorSet, 15, kSampled,
            {linearClampSampler_, taaHistory_[f ^ 1].view, VK_IMAGE_LAYOUT_GENERAL});
        add(frames_[f].descriptorSet, 16, kSampled, {nearestSampler_, shafts_.view, VK_IMAGE_LAYOUT_GENERAL});
    }
    add(storageSet_, 17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, taaHistory_[0].storageView, VK_IMAGE_LAYOUT_GENERAL});
    add(storageSet_, 18, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, taaHistory_[1].storageView, VK_IMAGE_LAYOUT_GENERAL});
    add(storageSet_, 19, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, resolved_.storageView, VK_IMAGE_LAYOUT_GENERAL});
    add(storageSet_, 20, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, shafts_.storageView, VK_IMAGE_LAYOUT_GENERAL});
    for (uint32_t f = 0; f < kFramesInFlight; ++f) {
        add(storageSet_, 22 + f, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, cloudHist_[f].storageView, VK_IMAGE_LAYOUT_GENERAL});
        add(storageSet_, 24 + f, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            {VK_NULL_HANDLE, cloudHistDist_[f].storageView, VK_IMAGE_LAYOUT_GENERAL});
    }
    add(storageSet_, 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, cloudColor_.storageView, VK_IMAGE_LAYOUT_GENERAL});
    add(storageSet_, 9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, cloudDepth_.storageView, VK_IMAGE_LAYOUT_GENERAL});
    for (uint32_t m = 0; m < kBloomMips; ++m)
        add(storageSet_, 11 + m, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {VK_NULL_HANDLE, bloomMipViews_[m], VK_IMAGE_LAYOUT_GENERAL});
    vkUpdateDescriptorSets(ctx_.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    writeHiZDescriptors();
}

void Renderer::onSwapchainRecreated() {
    // Called with the device idle (after Swapchain::recreate, or from the constructor).
    destroyScreenImages();
    createScreenImages();
    writeScreenDescriptors();
}

void Renderer::createPipelines() {
    VkPushConstantRange pushRange{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(DrawPush)};
    const VkDescriptorSetLayout setLayouts[] = {setLayout_, screenSetLayout_, storageSetLayout_};
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &layoutInfo, nullptr, &pipelineLayout_));

    // Compute: a few ints of push constants select what a shared shader does (skyview.comp, bloom.comp).
    VkPushConstantRange computePush{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    layoutInfo.setLayoutCount = 3;
    layoutInfo.pPushConstantRanges = &computePush;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &layoutInfo, nullptr, &computeLayout_));

    VkPushConstantRange shadowPush{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4)};
    layoutInfo.setLayoutCount = 0;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &shadowPush;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &layoutInfo, nullptr, &shadowLayout_));

    // Terrain shadow casters: the frame uniforms (camera position) + cascade matrix and node table address.
    VkPushConstantRange terrainShadowPush{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4) + 16};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pPushConstantRanges = &terrainShadowPush;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &layoutInfo, nullptr, &terrainShadowLayout_));
    // Cluster culling: the frame uniforms, the depth pyramid + buffer addresses and counts (terrain_cull.comp).
    const VkDescriptorSetLayout cullSets[] = {setLayout_, hizSetLayout_};
    VkPushConstantRange cullPush{VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = cullSets;
    layoutInfo.pPushConstantRanges = &cullPush;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &layoutInfo, nullptr, &cullLayout_));
    // Depth pyramid build: its set + source size and sample count, or the source level.
    VkPushConstantRange hizPush{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &hizSetLayout_;
    layoutInfo.pPushConstantRanges = &hizPush;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &layoutInfo, nullptr, &hizLayout_));
    layoutInfo.pSetLayouts = setLayouts;

    const VkFormat depth = Swapchain::depthFormat;
    // The main pass (these three) draws multisampled.
    // Models (player, crosshair): solid, so the cut-out path is compiled out.
    pipeline_ = makePipeline({.vert = "mesh.vert.spv",
                              .frag = "mesh.frag.spv",
                              .textured = true,
                              .colorFormat = hdrFormat_,
                              .depthFormat = depth,
                              .samples = msaaSamples_,
                              .cutoutPass = 0});
    // Terrain face records (no vertex input): solid faces keep early depth testing; leaves and plants get the
    // alpha test and, under MSAA, alpha to coverage.
    terrainPipeline_ = makePipeline({.vert = "terrain.vert.spv",
                                     .frag = "mesh.frag.spv",
                                     .vertexInput = false,
                                     .colorFormat = hdrFormat_,
                                     .depthFormat = depth,
                                     .samples = msaaSamples_,
                                     .cutoutPass = 0});
    terrainCutoutPipeline_ = makePipeline({.vert = "terrain.vert.spv",
                                           .frag = "mesh.frag.spv",
                                           .vertexInput = false,
                                           .colorFormat = hdrFormat_,
                                           .depthFormat = depth,
                                           .samples = msaaSamples_,
                                           .alphaToCoverage = true,
                                           .cutoutPass = 1});
    terrainShadowPipeline_ = makePipeline({.vert = "terrain_shadow.vert.spv",
                                           .vertexInput = false,
                                           .depthFormat = VK_FORMAT_D32_SFLOAT,
                                           .depthCompare = VK_COMPARE_OP_LESS_OR_EQUAL,
                                           .cull = VK_CULL_MODE_NONE,
                                           .shadowBias = true,
                                           .layout = terrainShadowLayout_});
    cullPipeline_ = makeComputePipeline("terrain_cull.comp.spv", cullLayout_);
    hizDepthPipeline_ = makeComputePipeline("hiz_depth.comp.spv", hizLayout_);
    hizReducePipeline_ = makeComputePipeline("hiz_reduce.comp.spv", hizLayout_);
    // Only where no geometry was drawn: the depth buffer still holds its clear value (0, reversed-Z).
    skyPipeline_ = makePipeline({.vert = "fullscreen.vert.spv",
                                 .frag = "sky.frag.spv",
                                 .vertexInput = false,
                                 .colorFormat = hdrFormat_,
                                 .depthFormat = depth,
                                 .samples = msaaSamples_,
                                 .depthWrite = false,
                                 .depthCompare = VK_COMPARE_OP_EQUAL,
                                 .cull = VK_CULL_MODE_NONE});
    // Depth is written so the underwater pass fogs the surface by its own distance. Both sides are drawn:
    // the surface is seen from below when diving.
    waterPipeline_ = makePipeline({.vert = "water.vert.spv",
                                   .frag = "water.frag.spv",
                                   .textured = true,  // water.vert reads locations 4-5 (darkness, block light)
                                   .colorFormat = hdrFormat_,
                                   .depthFormat = depth,
                                   .samples = msaaSamples_,
                                   .cull = VK_CULL_MODE_NONE,
                                   .blend = Blend::Premultiplied});
    underwaterPipeline_ = makePipeline({.vert = "fullscreen.vert.spv",
                                        .frag = "underwater.frag.spv",
                                        .vertexInput = false,
                                        .colorFormat = hdrFormat_,
                                        .cull = VK_CULL_MODE_NONE,
                                        .blend = Blend::Premultiplied});
    compositePipeline_ = makePipeline({.vert = "fullscreen.vert.spv",
                                       .frag = "cloud_composite.frag.spv",
                                       .vertexInput = false,
                                       .colorFormat = hdrFormat_,
                                       .cull = VK_CULL_MODE_NONE,
                                       .blend = Blend::Transmittance});
    tonemapPipeline_ = makePipeline({.vert = "fullscreen.vert.spv",
                                     .frag = "tonemap.frag.spv",
                                     .vertexInput = false,
                                     .colorFormat = swapchain_.colorFormat,
                                     .cull = VK_CULL_MODE_NONE});
    uiPipeline_ = makePipeline({.vert = "ui.vert.spv",
                                .frag = "ui.frag.spv",
                                .ui = true,
                                .colorFormat = swapchain_.colorFormat,
                                .cull = VK_CULL_MODE_NONE,
                                .blend = Blend::Alpha});
    // No culling: terrain meshes are not closed, and back faces stop light leaking through thin walls.
    shadowPipeline_ = makePipeline({.vert = "shadow.vert.spv",
                                    .positionOnly = true,
                                    .depthFormat = VK_FORMAT_D32_SFLOAT,
                                    .depthCompare = VK_COMPARE_OP_LESS_OR_EQUAL,
                                    .cull = VK_CULL_MODE_NONE,
                                    .shadowBias = true,
                                    .layout = shadowLayout_});

    // Precipitation: drawn after TAA into resolved_ (or into hdr_ without TAA), premultiplied, no depth attachment.
    const VkFormat postFormat = taaEnabled_ ? VK_FORMAT_R16G16B16A16_SFLOAT : hdrFormat_;
    precipPipeline_ = makePipeline({.vert = "precip.vert.spv",
                                    .frag = "precip.frag.spv",
                                    .vertexInput = false,
                                    .colorFormat = postFormat,
                                    .cull = VK_CULL_MODE_NONE,
                                    .blend = Blend::Premultiplied});
    sprayPipeline_ = makePipeline({.vert = "spray.vert.spv",
                                   .frag = "spray.frag.spv",
                                   .vertexInput = false,
                                   .colorFormat = postFormat,
                                   .cull = VK_CULL_MODE_NONE,
                                   .blend = Blend::Premultiplied});
    hazePipeline_ = makePipeline({.vert = "fullscreen.vert.spv",
                                  .frag = "rain_haze.frag.spv",
                                  .vertexInput = false,
                                  .colorFormat = postFormat,
                                  .cull = VK_CULL_MODE_NONE,
                                  .blend = Blend::Premultiplied});
    boltPipeline_ = makePipeline({.vert = "lightning.vert.spv",
                                  .frag = "lightning.frag.spv",
                                  .vertexInput = false,
                                  .colorFormat = postFormat,
                                  .cull = VK_CULL_MODE_NONE,
                                  .blend = Blend::Premultiplied});

    compute_.transmittance = makeComputePipeline("transmittance.comp.spv");
    compute_.multiScatter = makeComputePipeline("multiscatter.comp.spv");
    compute_.irradiance = makeComputePipeline("irradiance.comp.spv");
    compute_.coverage = makeComputePipeline("coverage.comp.spv");
    compute_.detail = makeComputePipeline("detail.comp.spv");
    compute_.skyView = makeComputePipeline("skyview.comp.spv");
    compute_.aerial = makeComputePipeline("aerial.comp.spv");
    compute_.clouds = makeComputePipeline("clouds.comp.spv");
    compute_.bloom = makeComputePipeline("bloom.comp.spv");
    compute_.taa = makeComputePipeline("taa.comp.spv");
    compute_.shafts = makeComputePipeline("underwater_shafts.comp.spv");
    compute_.weather = makeComputePipeline("weather.comp.spv");
    compute_.ocean = makeComputePipeline("ocean_detail.comp.spv");
    compute_.cloudsReconstruct = makeComputePipeline("clouds_reconstruct.comp.spv");
}

VkPipeline Renderer::makeComputePipeline(const char* name, VkPipelineLayout layout) {
    VkShaderModule module = loadShader(ctx_.device, name);
    VkComputePipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = layout ? layout : computeLayout_;
    VkPipeline pipeline;
    VK_CHECK(vkCreateComputePipelines(ctx_.device, pipelineCache_, 1, &info, nullptr, &pipeline));
    vkDestroyShaderModule(ctx_.device, module, nullptr);
    return pipeline;
}

VkPipeline Renderer::makePipeline(const PipelineDesc& desc) {
    VkShaderModule vert = loadShader(ctx_.device, desc.vert);
    VkShaderModule frag = desc.frag ? loadShader(ctx_.device, desc.frag) : VK_NULL_HANDLE;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";
    const VkBool32 cutoutValue = desc.cutoutPass > 0 ? VK_TRUE : VK_FALSE;
    const VkSpecializationMapEntry cutoutEntry{0, 0, sizeof(VkBool32)};
    const VkSpecializationInfo cutoutSpec{1, &cutoutEntry, sizeof(VkBool32), &cutoutValue};
    if (desc.cutoutPass >= 0) stages[1].pSpecializationInfo = &cutoutSpec;

    VkVertexInputBindingDescription vertexBinding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[6]{
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
        {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(Vertex, normal)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, color)},
        {3, 0, VK_FORMAT_R16G16_UINT, offsetof(Vertex, uv)},
        {4, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(Vertex, smoothNormal)},
        {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, farColor)},
    };
    // Shadow casters: the position, and the flags (smoothNormal.w) that mark plants, which cast no shadow.
    VkVertexInputAttributeDescription shadowAttributes[2]{
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
        {1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(Vertex, smoothNormal)},
    };
    VkVertexInputBindingDescription uiBinding{0, sizeof(UiVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription uiAttributes[5]{
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVertex, pos)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(UiVertex, uv)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(UiVertex, color)},
        {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(UiVertex, tint)},
        {4, 0, VK_FORMAT_R32_SINT, offsetof(UiVertex, layer)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (desc.ui) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &uiBinding;
        vertexInput.vertexAttributeDescriptionCount = 5;
        vertexInput.pVertexAttributeDescriptions = uiAttributes;
    } else if (desc.vertexInput) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &vertexBinding;
        vertexInput.vertexAttributeDescriptionCount = desc.positionOnly ? 2 : desc.textured ? 6 : 3;
        vertexInput.pVertexAttributeDescriptions = desc.positionOnly ? shadowAttributes : attributes;
    }

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = desc.cull;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;  // CCW meshes + Y-flipped projection
    raster.lineWidth = 1.0f;
    if (desc.shadowBias) {
        raster.depthClampEnable = ctx_.depthClamp ? VK_TRUE : VK_FALSE;
        raster.depthBiasEnable = VK_TRUE;
        raster.depthBiasConstantFactor = 0.0f;
        raster.depthBiasSlopeFactor = 1.75f;
    }

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = desc.samples;
    // Cut-out plants: their alpha becomes the sample coverage, which antialiases their edges under MSAA.
    multisample.alphaToCoverageEnable = desc.alphaToCoverage && desc.samples != VK_SAMPLE_COUNT_1_BIT ? VK_TRUE : VK_FALSE;

    const bool hasDepth = desc.depthFormat != VK_FORMAT_UNDEFINED;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = hasDepth ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = hasDepth && desc.depthWrite ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = desc.depthCompare;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (desc.blend != Blend::Opaque) {
        // Premultiplied: src + dst * (1 - a). Transmittance: src + dst * a (a = how much of the scene shows).
        // Alpha: src * a + dst * (1 - a).
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = desc.blend == Blend::Alpha ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
        blendAttachment.dstColorBlendFactor = desc.blend == Blend::Transmittance ? VK_BLEND_FACTOR_SRC_ALPHA
                                                                                 : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    const bool hasColor = desc.colorFormat != VK_FORMAT_UNDEFINED;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = hasColor ? 1 : 0;
    blend.pAttachments = &blendAttachment;

    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = hasColor ? 1 : 0;
    rendering.pColorAttachmentFormats = &desc.colorFormat;
    rendering.depthAttachmentFormat = desc.depthFormat;

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = frag ? 2 : 1;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &inputAssembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = desc.layout ? desc.layout : pipelineLayout_;
    VkPipeline pipeline;
    VK_CHECK(vkCreateGraphicsPipelines(ctx_.device, pipelineCache_, 1, &info, nullptr, &pipeline));

    vkDestroyShaderModule(ctx_.device, vert, nullptr);
    if (frag) vkDestroyShaderModule(ctx_.device, frag, nullptr);
    return pipeline;
}

void Renderer::queueUpload(VkBuffer dst, VkDeviceSize dstOffset, std::initializer_list<UploadPart> parts) {
    VkDeviceSize size = 0;
    for (const UploadPart& p : parts) size += p.size;
    if (size == 0) return;
    // Into this submission's staging slot; data that does not fit gets a one-off buffer instead.
    PendingCopy copy{};
    StagingSlot& slot = staging_[submitCount_ % kStagingSlots];
    const VkDeviceSize offset = (slot.head + 15) & ~VkDeviceSize(15);
    VmaAllocation allocation;
    char* out;
    if (offset + size <= kStagingSlotSize) {
        slot.head = offset + size;
        copy.src = slot.buffer.handle;
        copy.srcOffset = offset;
        allocation = slot.buffer.allocation;
        out = static_cast<char*>(slot.buffer.mapped) + offset;
    } else {
        copy.staging = createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                        VMA_ALLOCATION_CREATE_MAPPED_BIT);
        copy.src = copy.staging.handle;
        copy.srcOffset = 0;
        allocation = copy.staging.allocation;
        out = static_cast<char*>(copy.staging.mapped);
    }
    for (const UploadPart& p : parts) {
        if (p.size) std::memcpy(out, p.data, p.size);
        out += p.size;
    }
    VK_CHECK(vmaFlushAllocation(ctx_.allocator, allocation, copy.srcOffset, size));
    copy.dst = dst;
    copy.dstOffset = dstOffset;
    copy.size = size;
    pendingCopies_.push_back(copy);
}

VkDeviceAddress Renderer::addressOf(const Buffer& buffer) const {
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer.handle;
    return vkGetBufferDeviceAddress(ctx_.device, &info);
}

MeshHandle Renderer::uploadMesh(const MeshData& mesh) {
    const VkDeviceSize vertexBytes = mesh.vertices.size() * sizeof(Vertex);
    const VkDeviceSize indexBytes = mesh.indices.size() * sizeof(uint32_t);
    GpuMesh gpu;
    gpu.buffer = createBuffer(vertexBytes + indexBytes, kMeshUsage, 0, meshPool_);
    gpu.indexOffset = vertexBytes;
    gpu.indexCount = static_cast<uint32_t>(mesh.indices.size());
    gpu.shadowIndexCount = std::min(gpu.indexCount, mesh.shadowIndexCount);
    queueUpload(gpu.buffer.handle, 0, {{mesh.vertices.data(), vertexBytes}, {mesh.indices.data(), indexBytes}});

    MeshHandle handle;
    if (!freeHandles_.empty()) {
        handle = freeHandles_.back();
        freeHandles_.pop_back();
        meshes_[handle] = gpu;
    } else {
        handle = static_cast<MeshHandle>(meshes_.size());
        meshes_.push_back(gpu);
    }
    return handle;
}

TerrainHandle Renderer::uploadTerrain(const TerrainMesh& mesh, const glm::dvec3& origin, const glm::vec3& boundsCenter,
                                      float boundsRadius) {
    if (freeTerrainSlots_.empty()) {
        std::fprintf(stderr, "Renderer: terrain node table full (%u nodes), node not drawn\n", kMaxTerrainNodes);
        return kNoTerrain;
    }
    const TerrainHandle slot = freeTerrainSlots_.back();
    freeTerrainSlots_.pop_back();

    const VkDeviceSize cornerBytes = mesh.corners.size() * sizeof(TerrainCorner);
    const VkDeviceSize clusterBytes = mesh.clusters.size() * sizeof(TerrainCluster);
    const VkDeviceSize faceBytes = mesh.faces.size() * sizeof(TerrainFace);
    TerrainNode& node = terrainNodes_[slot];
    node.buffer = createBuffer(cornerBytes + clusterBytes + faceBytes, kMeshUsage, 0, meshPool_);
    node.shadowFirst = mesh.shadowFirst();
    node.shadowCount = mesh.shadowCount();
    node.faceCount = static_cast<uint32_t>(mesh.faces.size());
    node.clusterCount = static_cast<uint32_t>(mesh.clusters.size());
    node.shadowClusters.clear();
    for (const TerrainCluster& cl : mesh.clusters) {
        if (cl.segment != kSegLit && cl.segment != kSegLeaves) continue;
        // Every face normal is within acos(cosAngle) of the axis, so all face away from the light when the
        // axis is more than 90 degrees + that from it. Leaves are see-through: their far sides still show.
        const bool cullable = cl.segment == kSegLit && cl.cosAngle >= -1.0f;
        const float sinCone = std::sqrt(std::max(0.0f, 1.0f - cl.cosAngle * cl.cosAngle));
        node.shadowClusters.push_back({cl.firstFace, cl.faceCount, cl.axis, cullable ? -sinCone - 0.02f : -2.0f});
    }
    queueUpload(node.buffer.handle, 0,
                {{mesh.corners.data(), cornerBytes}, {mesh.clusters.data(), clusterBytes}, {mesh.faces.data(), faceBytes}});

    // The node table entry (terrain.glsl's loadNode).
    const VkDeviceAddress base = addressOf(node.buffer);
    const VkDeviceAddress corners = base, clusters = base + cornerBytes, faces = base + cornerBytes + clusterBytes;
    const glm::vec3 hi(origin);
    const glm::vec3 lo(origin - glm::dvec3(hi));
    uint32_t entry[24]{};
    auto put64 = [&](int at, VkDeviceAddress a) {
        entry[at] = static_cast<uint32_t>(a);
        entry[at + 1] = static_cast<uint32_t>(a >> 32);
    };
    put64(0, faces);
    put64(2, corners);
    put64(4, clusters);
    entry[6] = node.clusterCount;
    entry[7] = static_cast<uint32_t>(mesh.cellSize);
    std::memcpy(&entry[8], &hi, sizeof(hi));
    std::memcpy(&entry[12], &lo, sizeof(lo));
    const glm::vec4 bounds(boundsCenter, boundsRadius);
    std::memcpy(&entry[16], &bounds, sizeof(bounds));
    entry[20] = node.shadowFirst;
    entry[21] = node.shadowCount;
    entry[22] = node.faceCount;
    static_assert(sizeof(entry) == kTerrainNodeBytes);
    queueUpload(terrainTable_.handle, slot * kTerrainNodeBytes, {{entry, sizeof(entry)}});
    static const uint32_t kNoneVisible[kVisWords]{};  // the slot's previous node's clusters are not this one's
    queueUpload(terrainVisibility_.handle, VkDeviceSize(slot) * sizeof(kNoneVisible), {{kNoneVisible, sizeof(kNoneVisible)}});
    return slot;
}

void Renderer::destroyTerrain(TerrainHandle handle) {
    if (handle == kNoTerrain) return;
    // Frames already submitted may draw it: free the buffer and the slot once the next submitted frame is done.
    pendingGarbage_.push_back(terrainNodes_[handle].buffer);
    terrainNodes_[handle] = {};
    pendingFreedTerrain_.push_back(handle);
}

void Renderer::createTerrainResources() {
    terrainNodes_.resize(kMaxTerrainNodes);
    freeTerrainSlots_.reserve(kMaxTerrainNodes);
    for (uint32_t n = kMaxTerrainNodes; n-- > 0;) freeTerrainSlots_.push_back(n);  // lowest slots first

    constexpr VkBufferUsageFlags kAddressable =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    terrainTable_ = createBuffer(kMaxTerrainNodes * kTerrainNodeBytes, kAddressable | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    terrainIndices_ = createBuffer(VkDeviceSize(kMaxClusterFaces) * 6 * sizeof(uint32_t),
                                   VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    terrainCommands_ = createBuffer(4ull * kMaxTerrainDraws * sizeof(VkDrawIndexedIndirectCommand),
                                    kAddressable | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, 0);
    terrainVisibility_ = createBuffer(VkDeviceSize(kMaxTerrainNodes) * kVisWords * sizeof(uint32_t),
                                      kAddressable | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    terrainCounts_ = createBuffer(kTerrainCountsBytes, kAddressable | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0);
    for (Frame& f : frames_) {
        f.terrainCandidates = createBuffer(kMaxTerrainNodes * sizeof(uint32_t), kAddressable,
                                           VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                               VMA_ALLOCATION_CREATE_MAPPED_BIT);
        // One list per cascade, then the precipitation occlusion map's.
        f.shadowCommands = createBuffer(VkDeviceSize(kShadowCascades + 1) * kMaxShadowDraws * sizeof(VkDrawIndexedIndirectCommand),
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                            VMA_ALLOCATION_CREATE_MAPPED_BIT);
        f.statsReadback = createBuffer(kTerrainCountsBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                       VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }

    // Every face's two triangles, (0 1 2) (0 2 3) of its corners: gl_VertexIndex = face * 4 + corner, and a draw's
    // vertexOffset moves it to the cluster's first face.
    std::vector<uint32_t> indices(size_t(kMaxClusterFaces) * 6);
    for (uint32_t f = 0; f < kMaxClusterFaces; ++f) {
        const uint32_t b = f * 4;
        const uint32_t quad[6] = {b, b + 1, b + 2, b, b + 2, b + 3};
        std::memcpy(&indices[size_t(f) * 6], quad, sizeof(quad));
    }
    queueUpload(terrainIndices_.handle, 0, {{indices.data(), indices.size() * sizeof(uint32_t)}});
    const std::vector<uint32_t> zeros(size_t(kMaxTerrainNodes) * kVisWords, 0u);
    queueUpload(terrainVisibility_.handle, 0, {{zeros.data(), zeros.size() * sizeof(uint32_t)}});

    if (std::getenv("WORLDTHING_NO_CONE_CULL")) cullFlags_ &= ~1u;
    if (std::getenv("WORLDTHING_NO_HIZ")) hizEnabled_ = false;

    // The depth pyramid's sets: one per frame (its own depth buffer) and pyramid level (the level written).
    const VkDescriptorSetLayoutBinding hizBindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 3;
    layoutInfo.pBindings = hizBindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &layoutInfo, nullptr, &hizSetLayout_));
    constexpr uint32_t kSets = kFramesInFlight * kHizMaxLevels;
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kSets},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSets}};
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kSets;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &poolInfo, nullptr, &hizPool_));
    for (auto& frameSets : hizSets_) {
        std::array<VkDescriptorSetLayout, kHizMaxLevels> layouts;
        layouts.fill(hizSetLayout_);
        VkDescriptorSetAllocateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        info.descriptorPool = hizPool_;
        info.descriptorSetCount = kHizMaxLevels;
        info.pSetLayouts = layouts.data();
        VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &info, frameSets.data()));
    }
}

void Renderer::destroyTerrainResources() {
    for (TerrainNode& n : terrainNodes_)
        if (n.buffer.handle) destroyBuffer(n.buffer);
    for (Buffer* b : {&terrainTable_, &terrainIndices_, &terrainCommands_, &terrainCounts_, &terrainVisibility_})
        if (b->handle) destroyBuffer(*b);
    vkDestroyDescriptorPool(ctx_.device, hizPool_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, hizSetLayout_, nullptr);
    for (Frame& f : frames_)
        for (Buffer* b : {&f.terrainCandidates, &f.shadowCommands, &f.statsReadback})
            if (b->handle) destroyBuffer(*b);
}

// This frame's cull input (candidate nodes) and shadow draws, into the frame's host-visible buffers.
void Renderer::writeTerrainFrameData(Frame& frame, const FrameDrawLists& draws) {
    frame.candidateCount = 0;
    auto* slots = static_cast<uint32_t*>(frame.terrainCandidates.mapped);
    for (TerrainHandle h : draws.terrain)
        if (h != kNoTerrain && frame.candidateCount < kMaxTerrainNodes) slots[frame.candidateCount++] = h;
    VK_CHECK(vmaFlushAllocation(ctx_.allocator, frame.terrainCandidates.allocation, 0, VK_WHOLE_SIZE));

    auto* cmds = static_cast<VkDrawIndexedIndirectCommand*>(frame.shadowCommands.mapped);
    static const bool noLightCull = std::getenv("WORLDTHING_NO_SHADOW_FACE_CULL") != nullptr;  // A/B switch
    const bool lightFacing = !noLightCull && glm::dot(draws.shadowLightDir, draws.shadowLightDir) > 0.5f;
    for (int c = 0; c < kShadowCascades; ++c) {
        uint32_t n = 0;
        VkDrawIndexedIndirectCommand* out = cmds + size_t(c) * kMaxShadowDraws;
        if (draws.renderCascade[c])
            for (TerrainHandle h : draws.terrainShadow[c]) {
                if (h == kNoTerrain) continue;
                const TerrainNode& node = terrainNodes_[h];
                // The node's shadow range without the clusters facing away from the light, adjacent clusters
                // merged, in pieces the shared index buffer covers.
                auto emit = [&](uint32_t first, uint32_t end) {
                    while (first < end && n < kMaxShadowDraws) {
                        const uint32_t count = std::min(end - first, kMaxClusterFaces);
                        out[n++] = {count * 6, 1, 0, static_cast<int32_t>(first * 4), h};
                        ++timings_.shadowDraws;
                        timings_.shadowTriangles += count * 2;
                        first += count;
                    }
                };
                if (!lightFacing) {
                    emit(node.shadowFirst, node.shadowFirst + node.shadowCount);
                    continue;
                }
                uint32_t runFirst = 0, runEnd = 0;
                for (const ShadowCluster& cl : node.shadowClusters) {
                    if (glm::dot(cl.axis, draws.shadowLightDir) < cl.cullBelow) continue;
                    if (cl.first != runEnd) {
                        emit(runFirst, runEnd);
                        runFirst = cl.first;
                    }
                    runEnd = cl.first + cl.count;
                }
                emit(runFirst, runEnd);
            }
        frame.shadowCommandCount[c] = n;
    }
    {  // the precipitation occlusion map's casters (list kShadowCascades)
        uint32_t n = 0;
        VkDrawIndexedIndirectCommand* out = cmds + size_t(kShadowCascades) * kMaxShadowDraws;
        if (draws.renderPrecipOcclusion)
            for (TerrainHandle h : draws.precipCasters) {
                if (h == kNoTerrain) continue;
                const TerrainNode& node = terrainNodes_[h];
                for (uint32_t first = node.shadowFirst, end = node.shadowFirst + node.shadowCount; first < end && n < kMaxShadowDraws;) {
                    const uint32_t count = std::min(end - first, kMaxClusterFaces);
                    out[n++] = {count * 6, 1, 0, static_cast<int32_t>(first * 4), h};
                    first += count;
                }
            }
        frame.precipCommandCount = n;
    }
    VK_CHECK(vmaFlushAllocation(ctx_.allocator, frame.shadowCommands.allocation, 0, VK_WHOLE_SIZE));
}

void Renderer::destroyMesh(MeshHandle handle) {
    if (handle == kNoMesh) return;
    // Frames already submitted may reference it: free it once the next submitted frame has completed.
    pendingGarbage_.push_back(meshes_[handle].buffer);
    meshes_[handle] = {};
    freeHandles_.push_back(handle);
}

void Renderer::writeTimestamp(VkCommandBuffer cmd, uint32_t index) {
    if (queryPool_)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queryPool_,
                             frameIndex_ * kTimestampsPerFrame + index);
}

void Renderer::readTimestamps(Frame& frame) {
    if (!queryPool_ || !frame.timestampsWritten) return;
    uint64_t t[kTimestampsPerFrame];
    // The frame's fence has signalled, so its results are available without waiting.
    if (vkGetQueryPoolResults(ctx_.device, queryPool_, frameIndex_ * kTimestampsPerFrame, kTimestampsPerFrame,
                              sizeof(t), t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return;
    auto ms = [&](int a, int b) { return t[b] > t[a] ? static_cast<double>(t[b] - t[a]) * timestampPeriodMs_ : 0.0; };
    timings_.gpuUpload = ms(0, 1);
    timings_.gpuAtmosphere = ms(1, 2);
    timings_.gpuShadow = ms(2, 3);
    timings_.gpuOpaque = ms(3, 4);
    timings_.gpuWater = ms(4, 5);
    timings_.gpuClouds = ms(5, 6);
    timings_.gpuUnderwater = ms(6, 7);
    timings_.gpuTaa = ms(7, 8);
    timings_.gpuPrecip = ms(8, 9);
    timings_.gpuPost = ms(9, 10);
}

bool Renderer::drawFrame(const FrameUniforms& frameUniforms, const FrameDrawLists& draws) {
    using Clock = std::chrono::steady_clock;
    const auto waitStart = Clock::now();
    Frame& frame = frames_[frameIndex_];
    VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));
    readTimestamps(frame);

    uint32_t imageIndex = 0;
    VkResult acquire = vkAcquireNextImageKHR(ctx_.device, swapchain_.handle, UINT64_MAX,
                                             frame.imageAvailable, VK_NULL_HANDLE, &imageIndex);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) return false;
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) VK_CHECK(acquire);
    const auto recordStart = Clock::now();
    timings_.cpuWait = std::chrono::duration<double, std::milli>(recordStart - waitStart).count();

    VK_CHECK(vkResetFences(ctx_.device, 1, &frame.inFlight));
    // This slot's previous submission (and every one before it) has finished.
    // Garbage queued from now on belongs to this frame's submission.
    std::vector<Buffer> garbage = std::move(frame.garbage);
    frame.garbage.clear();
    for (Buffer& b : garbage) destroyBuffer(b);
    freeTerrainSlots_.insert(freeTerrainSlots_.end(), frame.freedTerrain.begin(), frame.freedTerrain.end());
    frame.freedTerrain.clear();

    if (frame.probeWritten) {  // the weather at the camera, as this slot's last frame saw it
        VK_CHECK(vmaInvalidateAllocation(ctx_.allocator, frame.weatherProbe.allocation, 0, VK_WHOLE_SIZE));
        std::memcpy(static_cast<void*>(&weatherProbe_), frame.weatherProbe.mapped, sizeof(weatherProbe_));
    }

    FrameUniforms uniforms = frameUniforms;
    // Water quality, and whether the water gets the scene copies (screen-space reflections, refraction) this frame.
    uniforms.water.extra.z = static_cast<float>(waterQuality_);
    uniforms.water.extra.w = waterQuality_ >= 2 && msaaSamples_ == VK_SAMPLE_COUNT_1_BIT &&
                                     uniforms.water.params.y < 0.5f && !draws.water.empty() ? 1.0f : 0.0f;
    // The cloud history is only good if last frame marched the clouds (not underwater, not switched off).
    const bool cloudsThisFrame = uniforms.cloudParams.w > 0.5f && uniforms.water.params.y < 0.5f;
    if (!cloudsRanLast_) uniforms.prevCamDelta.w = 0.0f;
    cloudsRanLast_ = cloudsThisFrame;
    if (!weatherReady_) uniforms.weatherParams.w = 7.0f;  // every face
    const VkExtent2D extent = swapchain_.extent;
    uniforms.viewport = glm::vec4(extent.width, extent.height, 1.0f / extent.width, 1.0f / extent.height);
    if (historyFresh_) {  // new or resized history images: nothing to reproject from yet
        uniforms.taa.z = 0.0f;
        uniforms.prevCamDelta.w = 0.0f;
        historyFresh_ = false;
    }
    std::memcpy(frame.uniforms.mapped, &uniforms, sizeof(FrameUniforms));
    VK_CHECK(vmaFlushAllocation(ctx_.allocator, frame.uniforms.allocation, 0, VK_WHOLE_SIZE));
    frame.uiVertexCount = static_cast<uint32_t>(std::min<size_t>(draws.ui.size(), kMaxUiVertices));
    if (frame.uiVertexCount > 0) {
        std::memcpy(frame.uiVertices.mapped, draws.ui.data(), frame.uiVertexCount * sizeof(UiVertex));
        VK_CHECK(vmaFlushAllocation(ctx_.allocator, frame.uiVertices.allocation, 0, VK_WHOLE_SIZE));
    }

    Buffer capture;
    if (!capturePath_.empty()) {
        capture = createBuffer(VkDeviceSize(extent.width) * extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        captureBuffer_ = capture.handle;
    }

    VK_CHECK(vkResetCommandBuffer(frame.cmd, 0));
    timings_.opaqueDraws = timings_.shadowDraws = timings_.waterDraws = 0;
    timings_.waterTriangles = 0;
    timings_.opaqueTriangles = timings_.shadowTriangles = 0;
    timings_.terrainClustersTested = timings_.terrainClustersOccluded = 0;
    if (frame.statsWritten) {  // what this slot's last frame drew, counted by the GPU's cull
        uint32_t counts[kTerrainCountsBytes / 4];
        VK_CHECK(vmaInvalidateAllocation(ctx_.allocator, frame.statsReadback.allocation, 0, VK_WHOLE_SIZE));
        std::memcpy(counts, frame.statsReadback.mapped, sizeof(counts));
        for (int list = 0; list < 4; ++list) timings_.opaqueDraws += std::min(counts[list], kMaxTerrainDraws);
        timings_.opaqueTriangles += uint64_t(counts[4]) * 2;
        timings_.terrainClustersTested = counts[5];
        timings_.terrainClustersOccluded = counts[6];
        // Occlusion culling pays for its split pass and pyramid (~0.1-0.15 ms) only when it hides enough: keep
        // it on while a measured frame hides >= 10% of the tested clusters, turn it on again at 15%.
        if (frame.statsOcclusion && counts[5] > 0)
            hizWanted_ = counts[6] >= (hizWanted_ ? 0.10 : 0.15) * counts[5];
    }
    // While it is off, every 16th frame measures what it would hide.
    hizThisFrame_ = hizEnabled_ && (hizWanted_ || ++hizProbeCounter_ % 16 == 0);
    frame.statsOcclusion = hizThisFrame_;
    timings_.occlusionPass = hizThisFrame_;
    writeTerrainFrameData(frame, draws);
    recordCommands(frame.cmd, imageIndex, uniforms, frame.descriptorSet, draws);
    frame.garbage.insert(frame.garbage.end(), pendingGarbage_.begin(), pendingGarbage_.end());
    pendingGarbage_.clear();
    frame.freedTerrain.insert(frame.freedTerrain.end(), pendingFreedTerrain_.begin(), pendingFreedTerrain_.end());
    pendingFreedTerrain_.clear();
    frame.statsWritten = true;
    frame.probeWritten = true;
    weatherReady_ = true;

    VkSemaphoreSubmitInfo waitInfo{};
    waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    waitInfo.semaphore = frame.imageAvailable;
    waitInfo.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkSemaphoreSubmitInfo signalInfo{};
    signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signalInfo.semaphore = swapchain_.renderFinished[imageIndex];
    signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkCommandBufferSubmitInfo cmdInfo{};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdInfo.commandBuffer = frame.cmd;

    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = 1;
    submit.pWaitSemaphoreInfos = &waitInfo;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cmdInfo;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &signalInfo;
    VK_CHECK(vkQueueSubmit2(ctx_.queue, 1, &submit, frame.inFlight));
    // The next submission's slot was last read three submissions ago, already waited on (see StagingSlot).
    ++submitCount_;
    staging_[submitCount_ % kStagingSlots].head = 0;

    if (capture.handle != VK_NULL_HANDLE) {
        VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));
        writeCapture(capture, extent);
        destroyBuffer(capture);
        captureBuffer_ = VK_NULL_HANDLE;
        capturePath_.clear();
    }

    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &swapchain_.renderFinished[imageIndex];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_.handle;
    present.pImageIndices = &imageIndex;
    VkResult presentResult = vkQueuePresentKHR(ctx_.queue, &present);

    frame.timestampsWritten = queryPool_ != VK_NULL_HANDLE;
    frameIndex_ = (frameIndex_ + 1) % kFramesInFlight;
    timings_.cpuRecord = std::chrono::duration<double, std::milli>(Clock::now() - recordStart).count();

    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR ||
        acquire == VK_SUBOPTIMAL_KHR)
        return false;
    VK_CHECK(presentResult);
    return true;
}

// LUTs and cloud noise that depend only on constants: generated once, in the first frame.
void Renderer::recordStaticGeneration(VkCommandBuffer cmd, VkDescriptorSet set) {
    constexpr auto kColor = VK_IMAGE_ASPECT_COLOR_BIT;
    for (Image* image : {&transmittance_, &multiScatter_, &irradiance_, &skyView_, &skyViewMoon_, &apScatter_,
                         &apTransmit_, &detail_, &weather_, &weather2_, &oceanDetail_})
        imageBarrier(cmd, image->handle, kColor, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                     VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    // The foam accumulates from frame to frame: it starts clear.
    imageBarrier(cmd, oceanFoam_.handle, kColor, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    {
        const VkClearColorValue zero{};
        const VkImageSubresourceRange all{kColor, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, oceanFoam_.handle, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    }
    imageBarrier(cmd, oceanFoam_.handle, kColor, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    imageBarrier(cmd, coverage_.handle, kColor, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                 VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, {0, 1});
    for (Image* depth : {&shadowMap_, &precipOcclusion_})
        imageBarrier(cmd, depth->handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_NONE, 0,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);

    const VkDescriptorSet sets[] = {set, screenSets_[frameIndex_], storageSet_};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout_, 0, 3, sets, 0, nullptr);
    auto computeToCompute = [&] {
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.transmittance);
    vkCmdDispatch(cmd, groups(kTransmittanceSize.width, 8), groups(kTransmittanceSize.height, 8), 1);
    computeToCompute();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.multiScatter);
    vkCmdDispatch(cmd, groups(kMultiScatterSize.width, 8), groups(kMultiScatterSize.height, 8), 1);
    computeToCompute();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.irradiance);
    vkCmdDispatch(cmd, groups(kIrradianceSize.width, 8), groups(kIrradianceSize.height, 8), 1);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.coverage);
    vkCmdDispatch(cmd, groups(kCoverageSize, 8), groups(kCoverageSize, 8), 6);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.detail);
    vkCmdDispatch(cmd, groups(kDetailSize.width, 4), groups(kDetailSize.height, 4), groups(kDetailSize.depth, 4));
    memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // Coverage mip chain (blurred mips give soft cloud shadows and stable distant clouds).
    for (uint32_t level = 1; level < coverage_.mips; ++level) {
        imageBarrier(cmd, coverage_.handle, kColor,
                     level == 1 ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_BLIT_BIT,
                     level == 1 ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     level == 1 ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {level - 1, 1});
        imageBarrier(cmd, coverage_.handle, kColor, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_BLIT_BIT,
                     VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     {level, 1});
        const int32_t src = static_cast<int32_t>(kCoverageSize >> (level - 1));
        const int32_t dst = std::max(src / 2, 1);
        VkImageBlit blit{};
        blit.srcSubresource = {kColor, level - 1, 0, 6};
        blit.srcOffsets[1] = {src, src, 1};
        blit.dstSubresource = {kColor, level, 0, 6};
        blit.dstOffsets[1] = {dst, dst, 1};
        vkCmdBlitImage(cmd, coverage_.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, coverage_.handle,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    const uint32_t last = coverage_.mips - 1;
    if (last > 0)
        imageBarrier(cmd, coverage_.handle, kColor, VK_PIPELINE_STAGE_2_BLIT_BIT, 0,
                     VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, {0, last});
    imageBarrier(cmd, coverage_.handle, kColor,
                 last > 0 ? VK_PIPELINE_STAGE_2_BLIT_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                 last > 0 ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 last > 0 ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, {last, 1});
}

void Renderer::recordShadows(VkCommandBuffer cmd, const FrameUniforms& uniforms, const FrameDrawLists& draws,
                             VkDescriptorSet set) {
    const Frame& frame = frames_[frameIndex_];
    const VkDeviceAddress table = addressOf(terrainTable_);
    // The previous frame's fragment shaders may still be reading the map (write-after-read). Cascades not
    // re-rendered this frame keep their contents: the layout change preserves them.
    imageBarrier(cmd, shadowMap_.handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                 kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);

    const VkViewport viewport{0.0f, 0.0f, float(shadowMapSize_), float(shadowMapSize_), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {shadowMapSize_, shadowMapSize_}};
    for (int i = 0; i < kShadowCascades; ++i) {
        if (!draws.renderCascade[i]) continue;
        VkRenderingAttachmentInfo depth{};
        depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth.imageView = shadowLayerViews_[i];
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo rendering{};
        rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering.renderArea = scissor;
        rendering.layerCount = 1;
        rendering.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &rendering);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        const glm::mat4& vp = uniforms.cascadeVP[i];
        if (frame.shadowCommandCount[i] > 0) {  // terrain: one indirect draw per node (or piece of one)
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainShadowPipeline_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainShadowLayout_, 0, 1, &set, 0, nullptr);
            vkCmdBindIndexBuffer(cmd, terrainIndices_.handle, 0, VK_INDEX_TYPE_UINT32);
            struct {
                glm::mat4 viewProj;
                VkDeviceAddress table;
                uint64_t pad;
            } push{vp, table, 0};
            vkCmdPushConstants(cmd, terrainShadowLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
            vkCmdDrawIndexedIndirect(cmd, frame.shadowCommands.handle,
                                     VkDeviceSize(i) * kMaxShadowDraws * sizeof(VkDrawIndexedIndirectCommand),
                                     frame.shadowCommandCount[i], sizeof(VkDrawIndexedIndirectCommand));
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_);
        for (const DrawCmd& draw : draws.shadow[i]) {
            const GpuMesh& mesh = meshes_[draw.mesh];
            if (mesh.shadowIndexCount == 0) continue;
            const glm::mat4 mvp = vp * draw.push.model;
            const VkDeviceSize vertexOffset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.buffer.handle, &vertexOffset);
            vkCmdBindIndexBuffer(cmd, mesh.buffer.handle, mesh.indexOffset, VK_INDEX_TYPE_UINT32);
            vkCmdPushConstants(cmd, shadowLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4), &mvp);
            vkCmdDrawIndexed(cmd, mesh.shadowIndexCount, 1, 0, 0, 0);
            ++timings_.shadowDraws;
            timings_.shadowTriangles += mesh.shadowIndexCount / 3;
        }
        vkCmdEndRendering(cmd);
    }

    imageBarrier(cmd, shadowMap_.handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
}

void Renderer::recordCommands(VkCommandBuffer cmd, uint32_t imageIndex, const FrameUniforms& uniforms,
                              VkDescriptorSet set, const FrameDrawLists& draws) {
    const bool underwater = uniforms.water.params.y > 0.5f;
    const bool shadows = uniforms.misc.z > 0.5f;
    const bool clouds = uniforms.cloudParams.w > 0.5f && !underwater;
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    if (queryPool_) vkCmdResetQueryPool(cmd, queryPool_, frameIndex_ * kTimestampsPerFrame, kTimestampsPerFrame);
    writeTimestamp(cmd, 0);

    // Pending mesh uploads: copy from staging, then make them visible to vertex input.
    if (!pendingCopies_.empty()) {
        Frame& frame = frames_[frameIndex_];
        for (PendingCopy& c : pendingCopies_) {
            const VkBufferCopy region{c.srcOffset, c.dstOffset, c.size};
            vkCmdCopyBuffer(cmd, c.src, c.dst, 1, &region);
            if (c.staging.handle) frame.garbage.push_back(c.staging);
        }
        pendingCopies_.clear();
        // Vertex input (meshes), and buffer-address reads of terrain nodes by the cull and the vertex shaders.
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT |
                          VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
    writeTimestamp(cmd, 1);

    // --- Atmosphere: per-frame sky-view LUT and aerial-perspective froxels -------------------------------
    if (!staticReady_) {
        recordStaticGeneration(cmd, set);
        staticReady_ = true;
    }
    if (screenImagesFresh_) {
        for (Image* image : {&cloudColor_, &cloudDepth_, &bloom_, &hiz_, &taaHistory_[0], &taaHistory_[1], &resolved_, &shafts_,
                              &cloudHist_[0], &cloudHist_[1], &cloudHistDist_[0], &cloudHistDist_[1]})
            imageBarrier(cmd, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_NONE, 0,
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        screenImagesFresh_ = false;
    }
    // Everything earlier on the queue that reads what this frame's compute passes overwrite must be done.
    memoryBarrier(cmd,
                  VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                  0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    // The cull binds only set 0 with its own layout: run it before the sets the cloud pass relies on are bound.
    recordTerrainCull(cmd, set, hizThisFrame_ ? CullPass::Early : CullPass::All);
    const VkDescriptorSet computeSets[] = {set, screenSets_[frameIndex_], storageSet_};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout_, 0, 3, computeSets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.skyView);
    // The sunlit sky, then the moonlit one: only while the moon gives light (readers skip it otherwise).
    const bool moonLit = uniforms.moonIllum.r + uniforms.moonIllum.g + uniforms.moonIllum.b > 0.0f;
    for (int32_t light = 0; light < (moonLit ? 2 : 1); ++light) {
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(light), &light);
        vkCmdDispatch(cmd, groups(kSkyViewSize.width, 8), groups(kSkyViewSize.height, 8), 1);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.aerial);
    vkCmdDispatch(cmd, groups(kApSize.width, 8), groups(kApSize.height, 8), 1);
    // Ocean detail waves (every water quality), and the foam they leave (medium and up).
    {
        const double t = uniforms.water.params.x;
        const double dt = oceanTime_ < 0.0 || t < oceanTime_ ? 0.0 : std::min(t - oceanTime_, 0.5);
        oceanTime_ = t;
        struct { float dt; int32_t foamOn, pad0, pad1; } push{static_cast<float>(dt), waterQuality_ >= 1 ? 1 : 0, 0, 0};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.ocean);
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, groups(kOceanDetailSize, 8), groups(kOceanDetailSize, 8), kOceanDetailMips);
    }
    // Weather: recomputed every few frames (weatherParams.w), then the camera's reading for the CPU.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.weather);
    if (uniforms.weatherParams.w > 0.5f) {
        // weatherParams.w = 1 + the face to recompute, or 7 for all of them.
        const int32_t face = static_cast<int32_t>(uniforms.weatherParams.w) - 1;
        const int32_t push[2] = {0, face >= 6 ? 0 : face};
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
        vkCmdDispatch(cmd, groups(kWeatherSize, 8), groups(kWeatherSize, 8), face >= 6 ? 6 : 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    {
        struct { int32_t mode, pad; VkDeviceAddress probe; } push{1, 0, addressOf(frames_[frameIndex_].weatherProbe)};
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, 1, 1, 1);
    }
    memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                      VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_HOST_READ_BIT);
    writeTimestamp(cmd, 2);

    if (shadows) recordShadows(cmd, uniforms, draws, set);
    if (draws.renderPrecipOcclusion) recordPrecipOcclusion(cmd, uniforms, set);
    writeTimestamp(cmd, 3);

    // --- Main pass into the HDR target: opaque, sky, water -------------------------------------------------
    const VkExtent2D extent = swapchain_.extent;
    imageBarrier(cmd, hdr_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    // This frame's own depth buffer: its last user is the submission this slot's fence already waited on, so
    // there is nothing earlier on the GPU to wait for (no source stage), and frames can overlap.
    // With MSAA the depth buffer is the resolve target, and resolves run in the colour-output stage.
    const bool msaa = msaaSamples_ != VK_SAMPLE_COUNT_1_BIT;
    const VkPipelineStageFlags2 depthStages = msaa ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : kDepthStages;
    const VkAccessFlags2 depthWrites = msaa ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
                                            : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    const VkImage depthImage = swapchain_.depthImages[frameIndex_];
    imageBarrier(cmd, depthImage, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_NONE, 0, depthStages,
                 msaa ? depthWrites
                      : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    if (msaa) {
        // The shared colour target was last written by the previous frame's main pass; depth is this frame's own.
        imageBarrier(cmd, msaaColor_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        imageBarrier(cmd, msaaDepth_[frameIndex_].handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_NONE, 0,
                     kDepthStages,
                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    }

    VkRenderingAttachmentInfo colorAttachment{};
    colorAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAttachment.imageView = hdr_.view;
    colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};

    VkRenderingAttachmentInfo depthAttachment{};
    depthAttachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAttachment.imageView = swapchain_.depthViews[frameIndex_];
    depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;  // clouds and the underwater pass sample it
    depthAttachment.clearValue.depthStencil = {0.0f, 0};     // reversed-Z: 0 is infinitely far
    if (msaa) {
        // Draw into the multisampled targets and resolve into the ones later passes read. Depth keeps sample 0:
        // the only resolve mode every GPU has.
        colorAttachment.imageView = msaaColor_.view;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        colorAttachment.resolveImageView = hdr_.view;
        colorAttachment.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        depthAttachment.imageView = msaaDepth_[frameIndex_].view;
        depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depthAttachment.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        depthAttachment.resolveImageView = swapchain_.depthViews[frameIndex_];
        depthAttachment.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    }

    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, extent};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &colorAttachment;
    rendering.pDepthAttachment = &depthAttachment;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent};
    if (hizThisFrame_) {
        // Occlusion culling splits the pass. Early half: the clusters visible last frame, kept unresolved.
        // Under MSAA its depth is resolved (farthest sample) for the pyramid, and the multisampled targets stay
        // attachments throughout: sampling them would cost a decompression and the GPU's own coarse depth.
        VkRenderingAttachmentInfo earlyColor = colorAttachment, earlyDepth = depthAttachment;
        earlyColor.storeOp = earlyDepth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        earlyColor.resolveMode = VK_RESOLVE_MODE_NONE;
        earlyColor.resolveImageView = VK_NULL_HANDLE;
        if (msaa) earlyDepth.resolveMode = hizDepthResolve_;
        VkRenderingInfo early = rendering;
        early.pColorAttachments = &earlyColor;
        early.pDepthAttachment = &earlyDepth;
        vkCmdBeginRendering(cmd, &early);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        drawTerrain(cmd, set, false, false);
        drawTerrain(cmd, set, true, false);
        vkCmdEndRendering(cmd);
        // Its depth -> the pyramid -> the late cull tests every cluster against it.
        recordHiZ(cmd, depthImage, depthStages, depthWrites);
        recordTerrainCull(cmd, set, CullPass::Late);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    }
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    const VkDescriptorSet graphicsSets[] = {set, screenSets_[frameIndex_]};
    // Terrain: solid faces first (early depth testing), then the alpha-tested leaves and plants. With occlusion
    // culling, the clusters the late cull found (the early ones are drawn already).
    drawTerrain(cmd, set, false, hizThisFrame_);
    drawTerrain(cmd, set, true, hizThisFrame_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 1, graphicsSets, 0, nullptr);
    drawMeshes(cmd, draws.opaque);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyPipeline_);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    writeTimestamp(cmd, 4);
    if (uniforms.water.extra.w > 0.5f) {
        // Split the pass: copy the scene so far (opaque + sky) for the water to sample, then go on drawing.
        vkCmdEndRendering(cmd);
        constexpr auto kColor = VK_IMAGE_ASPECT_COLOR_BIT, kDepth = VK_IMAGE_ASPECT_DEPTH_BIT;
        imageBarrier(cmd, hdr_.handle, kColor, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        imageBarrier(cmd, depthImage, kDepth, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        // The copies were last read by an earlier frame's water.
        imageBarrier(cmd, sceneColorCopy_.handle, kColor, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        imageBarrier(cmd, sceneDepthCopy_.handle, kDepth, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy region{};
        region.srcSubresource = {kColor, 0, 0, 1};
        region.dstSubresource = {kColor, 0, 0, 1};
        region.extent = {extent.width, extent.height, 1};
        vkCmdCopyImage(cmd, hdr_.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sceneColorCopy_.handle,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = kDepth;
        vkCmdCopyImage(cmd, depthImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sceneDepthCopy_.handle,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        imageBarrier(cmd, hdr_.handle, kColor, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        imageBarrier(cmd, depthImage, kDepth, VK_PIPELINE_STAGE_2_COPY_BIT, 0, kDepthStages,
                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
        imageBarrier(cmd, sceneColorCopy_.handle, kColor, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        imageBarrier(cmd, sceneDepthCopy_.handle, kDepth, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
        VkRenderingAttachmentInfo waterColor = colorAttachment, waterDepth = depthAttachment;
        waterColor.loadOp = waterDepth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        VkRenderingInfo waterPass = rendering;
        waterPass.pColorAttachments = &waterColor;
        waterPass.pDepthAttachment = &waterDepth;
        vkCmdBeginRendering(cmd, &waterPass);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
    }
    if (!draws.water.empty()) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPipeline_);
        const uint32_t draws0 = timings_.opaqueDraws;
        const uint64_t tris0 = timings_.opaqueTriangles;
        drawMeshes(cmd, draws.water);
        timings_.waterDraws = timings_.opaqueDraws - draws0;
        timings_.waterTriangles = timings_.opaqueTriangles - tris0;
        timings_.opaqueDraws = draws0, timings_.opaqueTriangles = tris0;
    }
    vkCmdEndRendering(cmd);
    writeTimestamp(cmd, 5);
    {  // the cull's counters, read back once this frame's fence has signalled
        const VkBufferCopy region{0, 0, kTerrainCountsBytes};
        vkCmdCopyBuffer(cmd, terrainCounts_.handle, frames_[frameIndex_].statsReadback.handle, 1, &region);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
                      VK_ACCESS_2_HOST_READ_BIT);
    }

    // The clouds and the underwater pass need the scene's depth.
    imageBarrier(cmd, depthImage, VK_IMAGE_ASPECT_DEPTH_BIT,
                 msaa ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                 depthWrites,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
    // Later passes draw single-sampled straight into hdr_.
    colorAttachment.imageView = hdr_.view;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.resolveMode = VK_RESOLVE_MODE_NONE;
    colorAttachment.resolveImageView = VK_NULL_HANDLE;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    rendering.pDepthAttachment = nullptr;

    // --- Clouds: half-res march, then composite over the scene ---------------------------------------------
    if (clouds) {
        // The cull and pyramid passes bound their own layouts since computeSets.
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout_, 0, 3, computeSets, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.clouds);
        vkCmdDispatch(cmd, groups(cloudNewExtent_.width, 8), groups(cloudNewExtent_.height, 8), 1);
        // The reconstruction reads the new quarter and the other slot's history (written last frame, ordered by
        // the frame-start barrier), and writes this slot's.
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.cloudsReconstruct);
        const int32_t slot = static_cast<int32_t>(frameIndex_);
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(slot), &slot);
        vkCmdDispatch(cmd, groups(cloudExtent_.width, 8), groups(cloudExtent_.height, 8), 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vkCmdBeginRendering(cmd, &rendering);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 2, graphicsSets, 0, nullptr);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
    }
    writeTimestamp(cmd, 6);

    if (underwater) {
        // Light shafts at half res first, then fog plus the upsampled shafts as a colour-only pass that samples
        // the scene's depth.
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout_, 0, 3, computeSets, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.shafts);
        vkCmdDispatch(cmd, groups(cloudExtent_.width, 8), groups(cloudExtent_.height, 8), 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vkCmdBeginRendering(cmd, &rendering);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, underwaterPipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 2, graphicsSets, 0, nullptr);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
    }
    // Without TAA, rain, snow, fog and lightning bolts draw straight into hdr_ here.
    const bool precip = !underwater && (uniforms.precipParams.x + uniforms.precipParams.y > 0.0f ||
                                        uniforms.weatherLocal.y > 0.003f || uniforms.weatherLocal2.x > 0.01f ||
                                        uniforms.weatherExtra.w > 0.5f ||
                                        uniforms.sprayParams.x + uniforms.sprayParams.y + uniforms.sprayParams.z > 0.0f);
    if (precip && !taaEnabled_) recordPrecipitation(cmd, uniforms, rendering, hdr_.view);
    writeTimestamp(cmd, 7);

    // --- TAA: the scene so far + the reprojected history -> this slot's history and resolved_ ---------------
    imageBarrier(cmd, hdr_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (taaEnabled_) {
        // The other slot's history was written by the last frame's TAA; resolved_ was last drawn into (the
        // precipitation pass) and read (bloom, tonemap) by the last frame.
        memoryBarrier(cmd,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        const VkDescriptorSet taaSets[] = {set, screenSets_[frameIndex_], storageSet_};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout_, 0, 3, taaSets, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.taa);
        const int32_t slot = static_cast<int32_t>(frameIndex_);
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(slot), &slot);
        vkCmdDispatch(cmd, groups(extent.width, 8), groups(extent.height, 8), 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    }
    writeTimestamp(cmd, 8);
    if (precip && taaEnabled_) {
        VkRenderingInfo post = rendering;
        recordPrecipitation(cmd, uniforms, post, resolved_.view);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    writeTimestamp(cmd, 9);

    // --- Bloom, then tonemap into the swapchain image ------------------------------------------------------
    if (uniforms.detail.z > 0.0f) {
        const VkDescriptorSet bloomSets[] = {set, screenSets_[frameIndex_], storageSet_};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout_, 0, 3, bloomSets, 0, nullptr);
        recordBloom(cmd);
    }
    const VkImage colorImage = swapchain_.images[imageIndex];
    imageBarrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT,
                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    colorAttachment.imageView = swapchain_.imageViews[imageIndex];
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tonemapPipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 2, graphicsSets, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    // HUD over the tonemapped image.
    if (const Frame& frame = frames_[frameIndex_]; frame.uiVertexCount > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, uiPipeline_);
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &frame.uiVertices.handle, &offset);
        vkCmdDraw(cmd, frame.uiVertexCount, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
    writeTimestamp(cmd, 10);

    if (captureBuffer_ != VK_NULL_HANDLE) {
        imageBarrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {extent.width, extent.height, 1};
        vkCmdCopyImageToBuffer(cmd, colorImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, captureBuffer_, 1, &region);
        imageBarrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_PIPELINE_STAGE_2_NONE, 0,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    } else {
        imageBarrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_NONE, 0,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }

    VK_CHECK(vkEndCommandBuffer(cmd));
}

// The top-down depth of the terrain around the camera (roofs, the ground above caves): rain and snow stop there.
// Drawn with the terrain shadow pipeline (sky-lit faces and leaves only, which is what precipitation lands on).
void Renderer::recordPrecipOcclusion(VkCommandBuffer cmd, const FrameUniforms& uniforms, VkDescriptorSet set) {
    const Frame& frame = frames_[frameIndex_];
    // The previous frame's vertex shaders may still be reading it.
    imageBarrier(cmd, precipOcclusion_.handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, 0,
                 kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView = precipOcclusion_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {1.0f, 0};
    const VkRect2D area{{0, 0}, {kPrecipOcclusionSize, kPrecipOcclusionSize}};
    const VkViewport viewport{0.0f, 0.0f, float(kPrecipOcclusionSize), float(kPrecipOcclusionSize), 0.0f, 1.0f};
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = area;
    rendering.layerCount = 1;
    rendering.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &area);
    if (frame.precipCommandCount > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainShadowPipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainShadowLayout_, 0, 1, &set, 0, nullptr);
        vkCmdBindIndexBuffer(cmd, terrainIndices_.handle, 0, VK_INDEX_TYPE_UINT32);
        struct {
            glm::mat4 viewProj;
            VkDeviceAddress table;
            uint64_t pad;
        } push{uniforms.precipVP, addressOf(terrainTable_), 0};
        vkCmdPushConstants(cmd, terrainShadowLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
        vkCmdDrawIndexedIndirect(cmd, frame.shadowCommands.handle,
                                 VkDeviceSize(kShadowCascades) * kMaxShadowDraws * sizeof(VkDrawIndexedIndirectCommand),
                                 frame.precipCommandCount, sizeof(VkDrawIndexedIndirectCommand));
    }
    vkCmdEndRendering(cmd);
    imageBarrier(cmd, precipOcclusion_.handle, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
}

// Rain haze, then the rain and snow particles, over target (resolved_ after TAA, or hdr_).
void Renderer::recordPrecipitation(VkCommandBuffer cmd, const FrameUniforms& uniforms, VkRenderingInfo rendering,
                                   VkImageView target) {
    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = target;
    color.imageLayout = target == resolved_.view ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    rendering.pColorAttachments = &color;
    rendering.colorAttachmentCount = 1;
    rendering.pDepthAttachment = nullptr;
    const VkDescriptorSet sets[] = {frames_[frameIndex_].descriptorSet, screenSets_[frameIndex_]};
    vkCmdBeginRendering(cmd, &rendering);
    const VkViewport viewport{0.0f, 0.0f, float(rendering.renderArea.extent.width),
                              float(rendering.renderArea.extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &rendering.renderArea);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 2, sets, 0, nullptr);
    // Lightning bolts first: the haze, rain and snow lie in front of them.
    const uint32_t boltSegments = static_cast<uint32_t>(uniforms.weatherExtra.w);
    if (boltSegments > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, boltPipeline_);
        vkCmdDraw(cmd, 6, std::min<uint32_t>(boltSegments, kMaxBoltSegments), 0, 0);
    }
    if (uniforms.weatherLocal.y > 0.003f || uniforms.weatherLocal2.x > 0.01f) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hazePipeline_);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    const uint32_t inner = static_cast<uint32_t>(uniforms.precipParams.x);
    const uint32_t outer = static_cast<uint32_t>(uniforms.precipParams.y);
    const uint32_t splashes = static_cast<uint32_t>(uniforms.precipParams.w);
    if (inner + outer + splashes > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, precipPipeline_);
        if (inner > 0) vkCmdDraw(cmd, 6, std::min(inner, kPrecipInner), 0, 0);
        if (outer > 0) vkCmdDraw(cmd, 6, std::min(outer, kPrecipOuter), 0, kPrecipInner);
        if (splashes > 0) vkCmdDraw(cmd, 6, std::min(splashes, kPrecipSplashes), 0, kPrecipInner + kPrecipOuter);
    }
    // Sea spray: one draw over the three kinds' instance ranges (the vertex shader hides the unused slots).
    const uint32_t whitecaps = std::min(static_cast<uint32_t>(uniforms.sprayParams.x), kSprayWhitecap);
    const uint32_t shores = std::min(static_cast<uint32_t>(uniforms.sprayParams.y), kSprayShore);
    const uint32_t drifts = std::min(static_cast<uint32_t>(uniforms.sprayParams.z), kSprayDrift);
    if (whitecaps + shores + drifts > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sprayPipeline_);
        if (whitecaps > 0) vkCmdDraw(cmd, 6, whitecaps, 0, 0);
        if (shores > 0) vkCmdDraw(cmd, 6, shores, 0, kSprayWhitecap);
        if (drifts > 0) vkCmdDraw(cmd, 6, drifts, 0, kSprayWhitecap + kSprayShore);
    }
    vkCmdEndRendering(cmd);
}

// Bloom down the half-res mip chain and back up (bloom.comp). The previous frame's tonemap read of mip 0 is
// covered by the barrier at the start of the frame.
void Renderer::recordBloom(VkCommandBuffer cmd) {
    auto pass = [&](int32_t mode, uint32_t level) {
        const int32_t push[2] = {mode, static_cast<int32_t>(level)};
        vkCmdPushConstants(cmd, computeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
        const uint32_t w = std::max(cloudExtent_.width >> level, 1u), h = std::max(cloudExtent_.height >> level, 1u);
        vkCmdDispatch(cmd, groups(w, 8), groups(h, 8), 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                          VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_.bloom);
    pass(0, 0);
    for (uint32_t level = 1; level < bloom_.mips; ++level) pass(1, level);
    for (uint32_t level = bloom_.mips - 1; level-- > 0;) pass(2, level);
}

void Renderer::writeCapture(const Buffer& buffer, VkExtent2D extent) {
    VK_CHECK(vmaInvalidateAllocation(ctx_.allocator, buffer.allocation, 0, VK_WHOLE_SIZE));
    std::FILE* f = std::fopen(capturePath_.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", extent.width, extent.height);
    const auto* px = static_cast<const uint8_t*>(buffer.mapped);
    const bool bgr = swapchain_.colorFormat == VK_FORMAT_B8G8R8A8_SRGB || swapchain_.colorFormat == VK_FORMAT_B8G8R8A8_UNORM;
    std::vector<uint8_t> row(extent.width * 3);
    for (uint32_t y = 0; y < extent.height; ++y) {
        for (uint32_t x = 0; x < extent.width; ++x) {
            const uint8_t* p = px + (size_t(y) * extent.width + x) * 4;
            row[x * 3 + 0] = bgr ? p[2] : p[0];
            row[x * 3 + 1] = p[1];
            row[x * 3 + 2] = bgr ? p[0] : p[2];
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
}

// Clusters of this frame's candidate nodes -> indirect draws (terrain_cull.comp), before the passes draw them.
void Renderer::recordTerrainCull(VkCommandBuffer cmd, VkDescriptorSet set, CullPass pass) {
    const Frame& frame = frames_[frameIndex_];
    if (pass != CullPass::Late) {
        // The previous frame drew from the commands and counts and copied the counts out: wait for that, then reset.
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdFillBuffer(cmd, terrainCounts_.handle, 0, kTerrainCountsBytes, 0);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
    if (frame.candidateCount > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeline_);
        // Set 1: the pyramid (any frame's level set: binding 1 is the whole pyramid).
        const VkDescriptorSet sets[] = {set, hizSets_[frameIndex_][0]};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullLayout_, 0, 2, sets, 0, nullptr);
        struct {
            VkDeviceAddress table, candidates, commands, counts, visibility;
            uint32_t candidateCount, maxDraws, flags, hizSize, hizLevels, pad;
        } push{addressOf(terrainTable_), addressOf(frame.terrainCandidates), addressOf(terrainCommands_),
               addressOf(terrainCounts_), addressOf(terrainVisibility_), frame.candidateCount, kMaxTerrainDraws,
               cullFlags_ | static_cast<uint32_t>(pass), hizExtent_.width | hizExtent_.height << 16, hiz_.mips, 0};
        static_assert(sizeof(push) == 64);
        vkCmdPushConstants(cmd, cullLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, frame.candidateCount, 1, 1);
    }
    memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
}

// The depth pyramid of the early half of the main pass (depthImage: its depth buffer, multisampled or not).
void Renderer::recordHiZ(VkCommandBuffer cmd, VkImage depthImage, VkPipelineStageFlags2 writeStages, VkAccessFlags2 writes) {
    imageBarrier(cmd, depthImage, VK_IMAGE_ASPECT_DEPTH_BIT, writeStages, writes,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
    // The pyramid's last readers: the culls (this frame's early one, the previous frame's late one).
    imageBarrier(cmd, hiz_.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                 VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                 VK_IMAGE_LAYOUT_GENERAL);
    const auto& sets = hizSets_[frameIndex_];
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hizDepthPipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hizLayout_, 0, 1, &sets[0], 0, nullptr);
    const uint32_t depthPush[4] = {swapchain_.extent.width, swapchain_.extent.height, 0, 0};
    vkCmdPushConstants(cmd, hizLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(depthPush), depthPush);
    vkCmdDispatch(cmd, groups(hizExtent_.width, 8), groups(hizExtent_.height, 8), 1);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hizReducePipeline_);
    for (uint32_t level = 1; level < hiz_.mips; ++level) {
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hizLayout_, 0, 1, &sets[level], 0, nullptr);
        const uint32_t reducePush[4] = {level - 1, 0, 0, 0};
        vkCmdPushConstants(cmd, hizLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(reducePush), reducePush);
        vkCmdDispatch(cmd, groups(std::max(hizExtent_.width >> level, 1u), 8),
                      groups(std::max(hizExtent_.height >> level, 1u), 8), 1);
    }
    memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // Back to a depth attachment for the late half (which draws into it, or resolves into it under MSAA).
    imageBarrier(cmd, depthImage, VK_IMAGE_ASPECT_DEPTH_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0, writeStages,
                 writeStages == kDepthStages
                     ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                     : writes,
                 VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
}

void Renderer::drawTerrain(VkCommandBuffer cmd, VkDescriptorSet set, bool cutout, bool late) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cutout ? terrainCutoutPipeline_ : terrainPipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 1, &set, 0, nullptr);
    vkCmdBindIndexBuffer(cmd, terrainIndices_.handle, 0, VK_INDEX_TYPE_UINT32);
    DrawPush push{};
    const VkDeviceAddress table = addressOf(terrainTable_);
    std::memcpy(static_cast<void*>(&push.model), &table, sizeof(table));  // terrain.vert reads the node table address here
    push.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
    vkCmdPushConstants(cmd, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                       &push);
    constexpr VkDeviceSize kStride = sizeof(VkDrawIndexedIndirectCommand);
    const uint32_t list = (late ? 2 : 0) + (cutout ? 1 : 0);  // terrain_cull.comp's lists
    vkCmdDrawIndexedIndirectCount(cmd, terrainCommands_.handle, list * kMaxTerrainDraws * kStride, terrainCounts_.handle,
                                  list * sizeof(uint32_t), kMaxTerrainDraws, kStride);
}

void Renderer::drawMeshes(VkCommandBuffer cmd, std::span<const DrawCmd> draws) {
    for (const DrawCmd& draw : draws) {
        const GpuMesh& mesh = meshes_[draw.mesh];
        if (mesh.indexCount == 0) continue;
        const VkDeviceSize vertexOffset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.buffer.handle, &vertexOffset);
        vkCmdBindIndexBuffer(cmd, mesh.buffer.handle, mesh.indexOffset, VK_INDEX_TYPE_UINT32);
        vkCmdPushConstants(cmd, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(DrawPush), &draw.push);
        vkCmdDrawIndexed(cmd, mesh.indexCount, 1, 0, 0, 0);
        ++timings_.opaqueDraws;
        timings_.opaqueTriangles += mesh.indexCount / 3;
    }
}
