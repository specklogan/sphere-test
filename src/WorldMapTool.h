#pragma once

#include <string>

class Terrain;

// Debug: equirectangular maps of the whole planet (base + "_biome.png", "_height.png", "_temperature.png",
// "_precipitation.png"; WORLDTHING_WORLDMAP_WIDTH pixels across, 2048 by default), plus the share of sea and of
// each biome, printed. Run with WORLDTHING_WORLDMAP=<base path>; the game then exits without opening a window.
void writeWorldMaps(const Terrain& terrain, const std::string& base);

// Debug (WORLDTHING_GEN_BENCH): times the generator's column functions on one thread and prints the results.
void benchGeneration(const Terrain& terrain);

// The world seed: WORLDTHING_SEED, or 1337.
unsigned worldSeed();
