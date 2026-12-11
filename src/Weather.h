#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

class WorldMap;

// What weather.comp (mode 1) reads back for the CPU each frame (std430, a couple of frames late).
struct WeatherProbe {
    static constexpr int kStormCells = 64;  // an 8 x 8 grid around the camera (Lightning picks strike sites)
    // At the camera: coverage, precipitation (only under cloud), snow fraction, cloud type. w < 0: nothing yet.
    glm::vec4 local{-1.0f};
    // At the camera: fog, wind 0..1, cloud overhead 0..1, cirrus.
    glm::vec4 local2{0.0f};
    // Per storm cell: xyz = planet direction of its centre, w = lightning potential 0..1.
    glm::vec4 storm[kStormCells]{};
};
static_assert(sizeof(WeatherProbe) == 32 + 16 * WeatherProbe::kStormCells);

// Weather: clouds and precipitation that follow the climate (WorldMap) and drift with large weather systems.
//
// The GPU does the per-texel work (shaders/weather.comp): from a static climate cubemap built here once
// (precipitation, sea-level temperature, macro elevation, land), the zonal wind bands and storm systems
// (WeatherSystems), and slowly evolving front noise, it writes two weather cubemaps in the planet frame: cloud
// coverage, cloud type, precipitation rate and its snow share; and cirrus, fog, wind and lightning potential.
// The clouds, their shadows, rain curtains, fog and the rain/snow particles all read them.
//
// The CPU only gets the weather around the camera back from the GPU (a couple of frames late) and smooths it;
// that drives the ambient dimming under overcast skies, the haze and fog, whether the precipitation pass runs
// and where lightning strikes.
class Weather {
public:
    // Debug and the Video Settings' weather selector: forces the weather everywhere (WORLDTHING_WEATHER = clear |
    // cloudy | rain | storm/thunder | snow | fog | downpour | blizzard | hurricane). Hurricane keeps the natural
    // weather and puts a tropical cyclone over the camera.
    enum class Override : int { None = 0, Clear, Cloudy, Rain, Thunder, Snow, Fog, Downpour, Blizzard, Hurricane, Count };
    static const char* overrideName(Override o);

    static constexpr int kClimateSize = 128;  // climate cubemap texels per face edge

    Weather();

    // RGBA8 texels of the climate cubemap, 6 faces of kClimateSize^2 in Vulkan's cube face order:
    // r = precipitation 0..1, g = sea-level temperature (-45..45 C -> 0..1), b = macro elevation (0..800 blocks
    // -> 0..1, sea floor 0), a = land.
    static std::vector<uint8_t> buildClimateCube(const WorldMap& map);

    // Feeds the GPU's reading around the camera.
    void update(double dt, const WeatherProbe& probe);

    // Smoothed weather at the camera: x = coverage, y = precipitation rate, z = snow fraction, w = cloud type.
    glm::vec4 local() const { return local_; }
    // x = fog, y = wind 0..1, z = cloud overhead 0..1, w = cirrus.
    glm::vec4 local2() const { return local2_; }
    Override override() const { return override_; }
    void setOverride(Override o) { override_ = o; }
    // The override as weather.comp's forced mode (0: natural weather).
    int shaderMode() const { return override_ == Override::Hurricane ? 0 : static_cast<int>(override_); }

    // Altitude (blocks above sea level) of the base of the cloud precipitation falls from, for the cloud type and
    // precipitation rate (clouds.glsl profileBase).
    static float rainCloudBase(float type, float rate);

private:
    Override override_ = Override::None;
    glm::vec4 local_{0.3f, 0.0f, 0.0f, 0.0f};
    glm::vec4 local2_{0.0f, 0.2f, 0.0f, 0.0f};
    bool primed_ = false;
};
