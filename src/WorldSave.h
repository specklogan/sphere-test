#pragma once

#include "Hud.h"
#include "World.h"

#include <glm/glm.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// Saved worlds. Each lives in its own folder under the saves root:
//   level.dat  the world's info, the clock and the player (small: the world list reads every one)
//   edits.dat  the player's block edits, a diff against the seed's generated terrain
// Both are little-endian binary with a magic and a format version, written to a .tmp file and renamed into
// place (the previous file is kept as *_old), so a crash mid-save never leaves a broken world.
namespace saves {

// $WORLDTHING_SAVE_DIR, else $XDG_DATA_HOME/WorldThing/saves, else ~/.local/share/WorldThing/saves.
std::filesystem::path root();
std::filesystem::path folderPath(const std::string& folder);

struct LevelData {
    WorldInfo info;
    double time = 0.0, orbitAngle = 0.0, spinAngle = 0.0, moonAngle = 0.0;
    glm::dvec3 position{0.0}, velocity{0.0}, forward{0.0, 1.0, 0.0};
    double pitch = 0.0;
    bool flying = false;
    int cameraMode = 0;
    std::array<Block, kHotbarSlots> hotbar{};
    int selected = 0;
    bool hotbarSet = false;
    glm::dvec3 spawnDir{0.0};
};

using EditList = std::vector<std::pair<uint64_t, Terrain::ColumnEdits>>;

// Reads a world's level.dat (falling back to level.dat_old); false with a reason on failure.
bool readLevel(const std::string& folder, LevelData& out, std::string& error);
bool readEdits(const std::string& folder, EditList& out, std::string& error);
// Write both files (creating the folder). Throw std::runtime_error on failure.
void writeLevel(const LevelData& level);
void writeEdits(const std::string& folder, const EditList& edits);

// Every readable world, most recently played first.
std::vector<WorldInfo> listWorlds();

// A new, unused folder name for a world name: unsafe characters become '_', taken names get " (2)", " (3)", ...
std::string uniqueFolder(const std::string& name);
// Changes the name shown in the list (the folder stays). False if the world cannot be read or written.
bool renameWorld(const std::string& folder, const std::string& newName);
bool deleteWorld(const std::string& folder);

// The seed for the text typed on the Create World screen: blank is random, a whole number is used as is
// (mod 2^32), anything else is hashed.
uint32_t parseSeed(const std::string& text);

}  // namespace saves
