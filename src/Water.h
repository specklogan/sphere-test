#pragma once

#include "Terrain.h"

#include <glm/glm.hpp>

// Ocean surface model shared by the CPU (waterline tests) and the water shaders.
//
// The sea surface is the sphere at radius planet::kRadius, displaced by a fixed set of directional waves.
// Each wave has a fixed 3D direction in planet-local space; on the sphere only its tangential part matters,
// so it never seams across cube faces. Phases are computed here in double precision relative to the camera,
// so the shaders only ever see camera-relative positions and small phase offsets.
namespace water {

inline constexpr int kWaveCount = 12;

// World-anchored UVs (caustics, foam noise) wrap with this period in blocks: large enough not to read as
// a repeat, small enough for float precision.
inline constexpr double kUvPeriod = 1024.0;

// Waves shorter than this never move geometry (the vertex shader's minimum wavelength near the camera).
inline constexpr double kMinGeometryWavelength = 4.0;

// Matches the water fields at the end of FrameUniforms in shaders/common.glsl (std140).
struct WaterUniforms {
    // [2i]   = xyz unit direction, w = wavenumber k (radians per block)
    // [2i+1] = x amplitude (blocks), y unused, z phase at the camera (radians), w chop (Q * k * A)
    glm::vec4 waves[2 * kWaveCount];
    glm::vec4 params;  // x = time (s, wrapped), y = camera underwater (0/1), z = camera depth below surface, w = total amplitude
    glm::vec4 basisU;  // xyz = d(lattice u)/d(position) at the camera, w = camera u mod kUvPeriod
    glm::vec4 basisV;  // xyz = d(lattice v)/d(position) at the camera, w = camera v mod kUvPeriod
    glm::vec4 extra;   // x = planet radius (sea level), y = 1 if the camera's water is open to the sky (0: in a cave)
};

WaterUniforms makeUniforms(const glm::dvec3& camPos, double time);

// Wave height above sea level (blocks) at a planet-local position, as the vertex shader computes it near the
// camera. waterDepth (blocks of water below the rest surface) damps the waves in the shallows.
double waveHeight(const glm::dvec3& p, double time, double waterDepth = 1e9);

// Wave damping in shallow water (0 at the shoreline, 1 from 3 blocks deep); matches water.vert.
double shallowFade(double waterDepth);

// Is the point under the (wavy) water surface, inside a water cell? Sets depthBelow to how far under, and cave to
// whether the water is enclosed underground rather than the open sea (still, and dark).
bool pointUnderwater(const Terrain& terrain, const glm::dvec3& p, double time, double* depthBelow = nullptr,
                     bool* cave = nullptr);

}  // namespace water
