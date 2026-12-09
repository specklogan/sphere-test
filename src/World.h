#pragma once

#include "PlanetLod.h"
#include "Player.h"
#include "Terrain.h"

#include <cstdint>
#include <memory>
#include <string>

class Renderer;

// Bump whenever world generation changes in a way that moves terrain: a save's edits are a diff against the
// generator's output, so a world made by another version may load with misplaced edits (the world list warns).
inline constexpr uint32_t kWorldGenVersion = 2;

enum class GameMode : uint8_t { Creative = 0, Survival = 1 };

// What the world list shows, and what level.dat stores besides the player and the clock.
struct WorldInfo {
    std::string name = "New World";
    std::string folder;  // directory under the saves root; empty for a world that is never saved
    uint32_t seed = 0;
    GameMode mode = GameMode::Creative;
    int64_t created = 0;     // Unix seconds
    int64_t lastPlayed = 0;  // Unix seconds
    uint32_t generatorVersion = kWorldGenVersion;
};

// Everything that belongs to one world: the terrain (generator and edits), its LOD meshes and the player.
// The renderer, the scripts and the sky outlive it, so the game can swap worlds without restarting.
class World {
public:
    World(Renderer& renderer, WorldInfo info);
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    Terrain& terrain() { return *terrain_; }
    const Terrain& terrain() const { return *terrain_; }
    PlanetLod& lod() { return *lod_; }
    const PlanetLod& lod() const { return *lod_; }
    Player& player() { return *player_; }
    const Player& player() const { return *player_; }

    bool saved() const { return !info.folder.empty(); }

    WorldInfo info;
    glm::dvec3 spawnDir{0.0};  // where the player first appeared (planet direction)

private:
    // Declaration order: the LOD's workers read the terrain, so they are stopped (lod_ destroyed) first.
    std::unique_ptr<Terrain> terrain_;
    std::unique_ptr<PlanetLod> lod_;
    std::unique_ptr<Player> player_;
};
