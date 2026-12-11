#pragma once

#include "Terrain.h"

#include <glm/glm.hpp>

// Ocean surface model shared by the CPU (waterline tests) and the water shaders.
//
// The sea surface is the sphere at radius planet::kRadius, displaced by a set of directional waves.
// Each wave has a 3D direction in planet-local space; on the sphere only its tangential part matters,
// so it never seams across cube faces. Phases are computed here in double precision relative to the camera,
// so the shaders only ever see camera-relative positions and small phase offsets.
//
// The wave set follows the wind (Sea): long swells with fixed directions, plus two "wind sea" slots of shorter
// waves spread about the wind direction. Wave directions never turn while a wave is visible (that would slide its
// phase far from the camera): when the wind turns, the active slot fades out while the other, aimed along the new
// wind, fades in. A slot's directions are only replaced while its amplitude is zero.
namespace water {

inline constexpr int kSwellCount = 4;
inline constexpr int kSlotWaves = 6;
inline constexpr int kWaveCount = kSwellCount + 2 * kSlotWaves;  // must match WAVE_COUNT in common.glsl

// World-anchored UVs (caustics, foam noise) wrap with this period in blocks: large enough not to read as
// a repeat, small enough for float precision.
inline constexpr double kUvPeriod = 1024.0;

// Waves shorter than this never move geometry (the vertex shader's minimum wavelength near the camera).
inline constexpr double kMinGeometryWavelength = 4.0;

struct Wave {
    glm::dvec3 dir;      // planet-local unit vector; only its tangential part acts on the surface
    double wavelength;   // blocks
    double amplitude;    // blocks (0: the wave is off)
    double chop;         // Gerstner steepness Q * k * A: horizontal pinch towards crests
};

// The sea state: the wave set for the current wind. Default-constructed it is a moderate breeze.
class Sea {
public:
    Sea();
    // windTangent: wind at the camera (planet frame, tangent, blocks/s); wind01: storminess 0..1.
    void update(double dt, const glm::dvec3& camPos, const glm::dvec3& windTangent, double wind01);

    const Wave* waves() const { return waves_; }
    double wind01() const { return wind01_; }
    // Wind direction at the camera (planet frame, unit tangent).
    glm::dvec3 windDir() const { return windDir_; }

private:
    void rebuild();
    void aimSlot(int slot, const glm::dvec3& up, const glm::dvec3& dir);

    Wave waves_[kWaveCount];
    glm::dvec3 slotDir_[2];  // wind direction each slot was aimed along
    double slotWeight_[2] = {1.0, 0.0};
    int active_ = 0;
    double wind01_ = 0.3;
    glm::dvec3 windDir_{1.0, 0.0, 0.0};
    bool started_ = false;
    double age_ = 0.0;  // seconds since the first update (the weather settles in the first few)
};

// Matches the water fields at the start of FrameUniforms in shaders/common.glsl (std140).
struct WaterUniforms {
    // [2i]   = xyz unit direction, w = wavenumber k (radians per block)
    // [2i+1] = x amplitude (blocks), y unused, z phase at the camera (radians), w chop (Q * k * A)
    glm::vec4 waves[2 * kWaveCount];
    glm::vec4 params;  // x = time (s, wrapped), y = camera underwater (0/1), z = camera depth below surface, w = total amplitude
    glm::vec4 basisU;  // xyz = d(lattice u)/d(position) at the camera, w = camera u mod kUvPeriod
    glm::vec4 basisV;  // xyz = d(lattice v)/d(position) at the camera, w = camera v mod kUvPeriod
    glm::vec4 extra;   // x = planet radius (sea level), y = 1 if the camera's water is open to the sky (0: in a cave)
    glm::vec4 wind;    // xy = wind direction (lattice u, v, unit), z = storminess 0..1 (smoothed), w = rain on the sea 0..1
};

WaterUniforms makeUniforms(const Sea& sea, const glm::dvec3& camPos, double time);

// Wave height above sea level (blocks) at a planet-local position, as the vertex shader computes it near the
// camera. waterDepth (blocks of water below the rest surface) damps the waves in the shallows.
double waveHeight(const Sea& sea, const glm::dvec3& p, double time, double waterDepth = 1e9);

// Wave damping in shallow water (0 at the shoreline, 1 from 3 blocks deep); matches water.vert.
double shallowFade(double waterDepth);

// Is the point under the (wavy) water surface, inside a water cell? Sets depthBelow to how far under, and cave to
// whether the water is enclosed underground rather than the open sea (still, and dark).
bool pointUnderwater(const Sea& sea, const Terrain& terrain, const glm::dvec3& p, double time,
                     double* depthBelow = nullptr, bool* cave = nullptr);

}  // namespace water
