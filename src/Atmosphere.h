#pragma once

#include <glm/glm.hpp>

#include <cstdint>

// Sky and cloud parameters, passed to the shaders in FrameUniforms (see shaders/atmosphere.glsl).
//
// Scale: Earth's atmosphere squeezed tenfold (one block of height ~ 10 m of air), so the sky is 6000 blocks
// thick and the sea-level haze has a mean free path of ~3000 blocks in blue. The planet itself is far smaller
// than Earth at that scale, which keeps the blue limb visible from orbit.
namespace atmosphere {

inline constexpr float kTopAltitude = 6000.0f;

inline const glm::vec3 kRayleighScattering{5.802e-5f, 13.558e-5f, 33.1e-5f};  // per block at sea level
inline constexpr float kRayleighScaleHeight = 800.0f;
inline constexpr float kMieScattering = 3.996e-5f;
inline constexpr float kMieExtinction = 4.44e-5f;
inline constexpr float kMieScaleHeight = 120.0f;
inline constexpr float kMieG = 0.8f;
inline const glm::vec3 kOzoneAbsorption{0.650e-5f, 1.881e-5f, 0.085e-5f};
inline constexpr float kOzonePeakAltitude = 2500.0f;

// Sun illuminance above the atmosphere. Pi makes a white surface facing the sun radiate 1.0.
inline const glm::vec3 kSunIlluminance{3.14159265f, 3.14159265f * 0.97f, 3.14159265f * 0.93f};

// Moonlight on the world, at full moon above the atmosphere. Far brighter than the real ratio (~1/400000 of
// sunlight) so moonlit nights read clearly; scaled by the phase (fraction^kMoonPhaseExponent: a half moon gives
// well under half the light of a full one) and faded in only once the sun has set. Cool, as moonlit scenes look.
inline const glm::vec3 kMoonIlluminance{0.16f * 0.78f, 0.16f * 0.88f, 0.16f * 1.0f};
inline constexpr float kMoonPhaseExponent = 1.7f;
inline constexpr float kEarthshine = 0.04f;  // planet-shine on the moon's dark side at new moon, vs full sunlight

// Bloom (post): pixels brighter than the threshold (after exposure, so in display units) bleed into a soft glow.
inline constexpr float kBloomThreshold = 1.4f;
inline constexpr float kBloomStrength = 0.06f;

// Exposure: lower by day, raised at night so the dark side still reads.
inline constexpr float kDayExposure = 0.85f;
inline constexpr float kNightExposure = 6.0f;

// Cloud shell. Fair-weather clouds start kCloudFairBase up; rain clouds hang lower, down to the shell's base.
inline constexpr float kCloudBase = 1100.0f;
inline constexpr float kCloudFairBase = 1400.0f;
inline constexpr float kCloudTop = 2600.0f;
inline constexpr float kCloudCoverage = 0.5f;      // unused: coverage comes from the weather (Weather.h)
inline constexpr float kCloudExtinction = 0.035f;  // per block at density 1
inline constexpr float kCloudDetailScale = 1.0f / 700.0f;  // detail noise tiles every 700 blocks
inline constexpr float kCloudShadowStrength = 0.9f;
// The cells ride the zonal wind bands (WeatherSystems); this slow turn of the whole field about a tilted axis
// keeps them changing shape as they go.
inline constexpr double kWindSpeed = 1.5;  // blocks per second at the cloud layer
inline constexpr float kCirrusAltitude = 4800.0f;  // the cirrus sheet (clouds.comp CIRRUS_ALT)

// Weather (Weather.h, shaders/weather.comp). Fronts drift with the zonal wind bands (WeatherSystems), slower
// than the cloud cells, and evolve as they go.
inline constexpr double kWeatherEvolve = 1.6e-4;     // front noise domain units per second (decorrelates in ~1 h)
inline constexpr float kSeasonAmplitude = 14.0f;     // degrees C of summer/winter swing at the poles

}  // namespace atmosphere
