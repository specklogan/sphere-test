#include "World.h"

World::World(Renderer& renderer, WorldInfo worldInfo)
    : info(std::move(worldInfo)),
      terrain_(std::make_unique<Terrain>(info.seed)),
      lod_(std::make_unique<PlanetLod>(renderer, *terrain_)),
      player_(std::make_unique<Player>(*terrain_)) {}
