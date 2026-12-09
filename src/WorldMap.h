#pragma once

#include "Planet.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <vector>

class Terrain;

// The planet's large-scale layout, worked out once at startup on a coarse grid (kGrid x kGrid cells per cube
// face, kCell columns each) and interpolated from then on:
//
// - shape fields: the continents (calibrated so a fixed share of the surface is sea), the mountain belts, hill
//   country, plateaus and the badlands mask, all raw noise values that Terrain::height turns into elevation;
// - the macro elevation (a smooth stand-in for the height without its small-scale detail);
// - the climate: sea-level annual mean temperature (degrees C) from latitude, continentality and noise, and
//   precipitation (0..1) from the latitude bands of the atmospheric circulation, distance from the sea and the
//   rain shadow of mountains upwind.
//
// The planet spins about its local +y axis, so latitude is asin(dir.y).
class WorldMap {
public:
    static constexpr int kGrid = 256;                                // cells per face edge
    static constexpr double kCell = double(planet::kFaceSize) / kGrid;  // columns per cell (256)
    static constexpr int kPad = 4;                                   // extra vertices past each face edge
    static constexpr int kVerts = kGrid + 1 + 2 * kPad;              // vertices per face edge
    static constexpr double kOceanFraction = 0.70;
    // Sea forced over the cube corners (see cornerPenalty): sin of the grid shear where it starts (~12.7 deg) and
    // where it is full (~22 deg), and how deep, in standard deviations of the continent noise.
    static constexpr double kCornerShearStart = 0.22, kCornerShearFull = 0.375, kCornerSeaDepth = 3.0;
    static constexpr double kLapse = 0.036;  // degrees C colder per block of height (Terrain, Weather)

    // Interpolated fields at a point. Shape fields are raw noise (roughly -1..1).
    struct Sample {
        float continent;  // signed, in standard deviations of the continent noise: > 0 is land-ish, 0 the coast
        float belt;       // mountain belt noise: belts follow its zero set
        float hilly;      // hill country where high
        float plateau;    // tablelands where high
        float mesa;       // badlands where high (in dry heat); this and the climate are warped (Terrain::climateDir)
        float macro;      // macro elevation, blocks
        float temp0;      // sea-level temperature, degrees C
        float precip;     // precipitation, 0..1
    };

    WorldMap(const Terrain& terrain, uint32_t seed);

    // Fields at a lattice point of a face (u, v may lie a little past the face edges).
    Sample sample(int face, double u, double v) const;
    Sample sample(const glm::dvec3& dir) const;

    // The raw continent noise (before calibration) and the calibration: continent = (raw - threshold) / sigma.
    double continentRaw(const glm::dvec3& p) const;
    // How far the continent field is pushed under the sea (in standard deviations) where the cube-sphere grid is
    // most sheared, near the 8 cube corners, so the worst-distorted blocks end up on the ocean floor.
    static double cornerPenalty(const glm::dvec3& dir);
    double threshold() const { return threshold_; }
    double sigma() const { return sigma_; }

    // Elevation of the continent alone: coastal lowlands and interior uplands, shelf, slope and abyssal plain.
    static double baseElevation(double continent);
    // Mean of Terrain::ridged over the sphere, for the macro elevation of mountain belts.
    static constexpr double kRidgedMean = 0.42;
    // Elevation the shape fields alone give (Terrain::height adds the detail on top), in blocks.
    static double macroElevation(double continent, double belt, double hilly, double plateau);
    static constexpr double kMountainHeight = 560.0;  // ridged noise amplitude in the belts
    // Tablelands: raised flat interiors.
    static double plateauHeight(double plateau, double continent);
    // Squeezes the highest peaks down.
    static double compressPeaks(double h) { return h > 500.0 ? 500.0 + (h - 500.0) * 0.55 : h; }
    // Mountain belt strength 0..1 from the belt noise and continent value.
    static double beltMask(double belt, double continent);

    // Sea-level climate at a direction from its fields (used for the grid; exposed for the map tool).
    double temperatureAt(const glm::dvec3& dir, double continent) const;

private:
    void computeShape(int face);
    void computeClimate(int face);
    float lookup(const std::vector<float>& f, int face, double u, double v) const;
    size_t index(int face, int x, int y) const { return (size_t(face) * kVerts + size_t(y)) * kVerts + size_t(x); }
    glm::dvec3 vertexDir(int face, int x, int y) const {
        return planet::latticeDir(face, (x - kPad) * kCell, (y - kPad) * kCell);
    }
    double precipitationAt(const glm::dvec3& dir, double continent, double macro) const;

    const Terrain& terrain_;
    uint32_t seed_;
    double threshold_ = 0.0, sigma_ = 1.0;
    std::vector<float> continent_, belt_, hilly_, plateau_, mesa_, macro_, temp0_, precip_;
};
