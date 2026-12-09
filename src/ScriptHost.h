#pragma once

#include "Hud.h"
#include "PlanetLod.h"
#include "Player.h"
#include "ScriptApi.h"
#include "Terrain.h"

#include <string>

struct GLFWwindow;

// Engine state the scripting API operates on. Lives in App; main thread only. The world pointers change when
// the game swaps worlds (between frames, never during a script update).
struct ScriptContext {
    Terrain* terrain;
    PlanetLod* lod;
    Player* player;
    GLFWwindow* window;

    PlayerInput playerInput;  // set by the script each frame, consumed by Player::update
    std::string status;       // HUD status text set by the script
    HotbarState hotbar;       // set by the script; drawn by the HUD
    int requestedScreen = 0;  // set by the script (WtNativeApi::openScreen), applied by App after the update
};

// Fills the native API table and binds it to ctx (one context per process).
WtNativeApi makeNativeApi(ScriptContext& ctx);

// Hosts the .NET runtime (CoreCLR via hostfxr) and the managed gameplay layer.
// Construction loads the runtime and WorldThing.Engine.dll from scriptDir, which in turn loads
// Game.dll and hot-reloads it when it is rebuilt. Throws with a readable message on failure.
class ScriptHost {
public:
    ScriptHost(ScriptContext& ctx, const std::string& scriptDir);
    ~ScriptHost();
    ScriptHost(const ScriptHost&) = delete;
    ScriptHost& operator=(const ScriptHost&) = delete;

    void update(const WtFrameInfo& frame);
    double lastUpdateMicros() const { return lastUpdateMicros_; }

private:
    WtNativeApi api_{};
    WtManagedCallbacks callbacks_{};
    double lastUpdateMicros_ = 0.0;
};

// Resolves the scripts directory: $WORLDTHING_SCRIPT_DIR, else the build-time default.
std::string defaultScriptDir();
