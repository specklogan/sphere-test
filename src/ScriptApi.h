#pragma once

#include <cstddef>
#include <cstdint>

// The C ABI between the engine and the managed (C#) gameplay layer.
//
// Every type here is plain data with explicit padding, and is mirrored field for field in
// scripting/WorldThing.Engine/Interop.cs. Change both sides together and bump kScriptApiVersion.
// Booleans are int32 (0/1) so the structs stay blittable on the C# side.
//
// Threading: everything is called on the main thread only. Managed code never runs on job workers.

inline constexpr uint32_t kScriptApiVersion = 6;

extern "C" {

struct WtDouble3 {
    double x, y, z;
};

struct WtCell {
    int32_t face, i, j, k;
};

struct WtRayHit {
    WtCell hit;
    WtCell before;      // valid when hasBefore != 0
    int32_t hasBefore;
    int32_t pad;
};

struct WtLatticePos {
    int32_t face;
    int32_t pad;
    double u, v, k;
};

struct WtPlayerState {
    WtDouble3 position;  // feet, planet-local
    WtDouble3 velocity;
    WtDouble3 up;
    WtDouble3 forward;   // horizontal heading
    WtDouble3 lookDir;
    WtDouble3 eye;
    WtDouble3 camera;
    double altitude;     // above sea level
    // thirdPerson: the camera mode, 0 = first person, 1 = behind, 2 = in front. inWater: swimming (body centre in water).
    int32_t flying, thirdPerson, onGround, inWater;
};

struct WtPlayerInput {
    int32_t forward, back, left, right, jump, down, sprint, pad;
    double lookDx, lookDy;  // mouse delta in pixels
};

enum WtEventType : int32_t {
    WtEventKey = 0, WtEventMouseButton = 1, WtEventScroll = 2, WtEventHotbarSet = 3, WtEventWorldLoaded = 4
};

// GLFW codes: code = GLFW key or mouse button, action = GLFW_PRESS / RELEASE / REPEAT.
// Scroll: code = +1 (wheel up / away) or -1 (down), action = GLFW_PRESS.
// HotbarSet (from the item selection screen): code = block id to put in slot `mods`, or 0 (Air) to only select
// that slot; action = GLFW_PRESS.
// WorldLoaded: the game has just entered a world (created or loaded from a save): the terrain, the player and the
// hotbar (getHotbar) are the new world's. First event of that frame; code = action = mods = 0.
struct WtInputEvent {
    int32_t type, code, action, mods;
};

struct WtFrameInfo {
    double dt;
    double time;  // seconds since start
    double mouseDx, mouseDy;
    const WtInputEvent* events;
    int32_t eventCount;
    int32_t mouseCaptured;
};

struct WtBlockEdit {
    WtCell cell;
    uint8_t block;
    uint8_t pad[3];
};

// Engine services the managed side calls. Filled by C++.
struct WtNativeApi {
    uint32_t version, structSize, blockCount, reserved;

    void (*log)(int32_t level, const char* utf8, int32_t length);  // level: 0 info, 1 warning, 2 error

    // World. Edits rebuild the affected meshes automatically.
    uint8_t (*getBlock)(int32_t face, int32_t i, int32_t j, int32_t k);
    void (*setBlock)(int32_t face, int32_t i, int32_t j, int32_t k, uint8_t block);
    void (*setBlocks)(const WtBlockEdit* edits, int32_t count);
    int32_t (*columnHeight)(int32_t face, int32_t i, int32_t j);
    void (*worldToLattice)(const WtDouble3* position, WtLatticePos* out);
    void (*latticeToWorld)(int32_t face, double u, double v, double k, WtDouble3* out);

    // Physics queries.
    int32_t (*raycast)(const WtDouble3* origin, const WtDouble3* dir, double maxDistance, WtRayHit* out);

    // Player. Movement is simulated in C++ from the input the script sets each frame.
    void (*getPlayer)(WtPlayerState* out);
    void (*setPlayerInput)(const WtPlayerInput* input);
    void (*setFlying)(int32_t flying);
    void (*setThirdPerson)(int32_t mode);  // the camera mode, as WtPlayerState::thirdPerson
    int32_t (*playerOverlapsCell)(const WtCell* cell);

    // Input polling (GLFW codes).
    int32_t (*isKeyDown)(int32_t key);
    int32_t (*isMouseButtonDown)(int32_t button);

    // HUD.
    void (*setStatusText)(const char* utf8, int32_t length);
    // The hotbar: `count` slots (block ids, 0 = empty; at most 9 are shown) and the selected index.
    void (*setHotbar)(const uint8_t* slots, int32_t count, int32_t selected);
    // The hotbar as last set (it outlives script reloads): fills 9 slots and the selection, returns 0 if never set.
    int32_t (*getHotbar)(uint8_t* slots, int32_t* selected);
    // Opens a screen: 1 = item selection (closed again by the player). Takes effect after this frame's update.
    void (*openScreen)(int32_t screen);
};

// Entry points the managed side provides. Filled by C#.
struct WtManagedCallbacks {
    uint32_t version, structSize;
    void (*update)(const WtFrameInfo* frame);
    void (*shutdown)();
};

// WorldThing.Host.Initialize (in WorldThing.Engine.dll): returns 0 on success.
using WtInitializeFn = int32_t (*)(const WtNativeApi* api, WtManagedCallbacks* callbacks, const char* scriptDir);

}  // extern "C"

static_assert(sizeof(WtRayHit) == 40);
static_assert(sizeof(WtLatticePos) == 32);
static_assert(sizeof(WtPlayerState) == 7 * 24 + 8 + 16);
static_assert(sizeof(WtPlayerInput) == 48);
static_assert(sizeof(WtFrameInfo) == 48);
static_assert(sizeof(WtBlockEdit) == 20);
static_assert(sizeof(WtNativeApi) == 16 + 19 * sizeof(void*));
static_assert(sizeof(WtManagedCallbacks) == 8 + 2 * sizeof(void*));
