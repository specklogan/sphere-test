#include "App.h"
#include "Terrain.h"
#include "WorldMapTool.h"

#include <cstdio>
#include <cstdlib>
#include <exception>

int main() {
    try {
        if (std::getenv("WORLDTHING_GEN_BENCH")) {
            const Terrain terrain(worldSeed());
            benchGeneration(terrain);
            return 0;
        }
        if (const char* map = std::getenv("WORLDTHING_WORLDMAP")) {
            const Terrain terrain(worldSeed());
            writeWorldMaps(terrain, map);
            return 0;
        }
        App app;
        app.run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Fatal: %s\n", e.what());
        return 1;
    }
    return 0;
}
