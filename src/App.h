#pragma once

#include "Gui.h"
#include "PlanetLod.h"
#include "Player.h"
#include "PlayerModel.h"
#include "Renderer.h"
#include "ScriptHost.h"
#include "Settings.h"
#include "SkyBodies.h"
#include "Lightning.h"
#include "Weather.h"
#include "WeatherSystems.h"
#include "Terrain.h"
#include "World.h"

#include <memory>
#include <string>

struct GLFWwindow;
struct GLFWmonitor;

// RAII wrapper for GLFW init + a Vulkan-ready window.
struct Window {
    Window(int width, int height, const char* title);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    VkExtent2D framebufferExtent() const;

    GLFWwindow* handle = nullptr;
};

class App {
public:
    App();
    void run();

private:
    // Title: the menus over the showcase world. Loading: a world is being built or its terrain streamed in.
    // Playing: in a world.
    enum class Mode { Title, Loading, Playing };
    // What a loading screen is for.
    struct PendingLoad {
        enum class Kind { None, Title, Play, Create } kind = Kind::None;
        std::string folder;  // Play
        WorldInfo info;      // Create: name, seed and mode
    };

    Terrain& terrain() { return world_->terrain(); }
    const Terrain& terrain() const { return world_->terrain(); }
    PlanetLod& lod() { return world_->lod(); }
    const PlanetLod& lod() const { return world_->lod(); }
    Player& player() { return world_->player(); }
    const Player& player() const { return world_->player(); }

    void enterWorld(std::unique_ptr<World> world);  // makes it current: scripts, climate, per-world caches
    std::unique_ptr<World> makeTitleWorld();
    void setupTitleScene();
    glm::dvec3 findTitleSpot() const;
    void updateTitleCamera(double dt);
    void beginLoading(PendingLoad load, const std::string& title, const std::string& detail);
    bool performLoad(PendingLoad& load);
    void updateLoading(double dt);
    void saveWorld();  // no-op for unsaved worlds (title, debug runs)
    void applyDebugSetup();
    void placeTestTorches();
    void applyDebugCursor();

    void update(double dt);
    void render();
    void recreateSwapchain();
    // Switches the window between windowed, borderless (fullscreen windowed) and fullscreen, and saves the choice.
    void applyDisplayMode(DisplayMode mode);
    void applyVideoSettings(const VideoSettings& old, bool force);
    GLFWmonitor* currentMonitor() const;  // the monitor the window is on (most overlap), else the primary
    void rememberWindowedRect();          // the windowed position and size, to restore when leaving fullscreen
    void setMouseCaptured(bool captured);
    void setScreen(Gui::Screen screen);  // opens or closes a menu, releasing or recapturing the mouse
    void applyGuiActions();
    void updateGuiCursor(double windowX, double windowY);
    glm::dmat3 planetRotation() const;    // inertial <- planet-local (tilt and spin)
    glm::dvec3 planetPosition() const;    // planet centre in the inertial frame (the sun at the origin)
    glm::dvec3 sunPositionLocal() const;  // sun position in the planet's rotating frame
    glm::dvec3 findSpawnDirection() const;
    void spawnUnderground(const std::string& mode);
    void updateBench(double dt);
    void printBenchReport() const;

    static void onFramebufferResize(GLFWwindow* window, int width, int height);
    static void onMouseButton(GLFWwindow* window, int button, int action, int mods);
    static void onCursorPos(GLFWwindow* window, double x, double y);
    static void onKey(GLFWwindow* window, int key, int scancode, int action, int mods);
    static void onChar(GLFWwindow* window, unsigned codepoint);
    static void onScroll(GLFWwindow* window, double dx, double dy);
    static void onWindowFocus(GLFWwindow* window, int focused);
    void gatherTorchLights(const glm::dvec3& cam, FrameUniforms& uniforms) const;

    // Declaration order = construction order; destruction runs in reverse.
    Window window_;
    VulkanContext context_;
    Swapchain swapchain_;
    Renderer renderer_;
    std::unique_ptr<World> world_;  // the current world (swapped between frames); after renderer_: frees GPU buffers
    ScriptContext scriptCtx_;
    std::unique_ptr<ScriptHost> scripts_;  // after everything the scripts touch: shut down first

    Mode mode_ = Mode::Loading;
    PendingLoad pending_;
    Mode afterLoading_ = Mode::Title;
    std::string loadingTitle_;
    double loadingTime_ = 0.0;
    int loadingFrames_ = 0;
    double autosaveTimer_ = 0.0;  // seconds of play since the last save
    double titleYaw_ = 0.0;       // the title camera's heading (radians)
    std::string debugScreen_;     // WORLDTHING_SCREEN, for a front-end screen: opened once the title is up

    MeshHandle sphereMesh_ = kNoMesh;
    PlayerModel playerModel_;  // the body (third person) or hand and held item (first person)
    bool swingClicked_ = false;  // a break/place click since the last update
    std::vector<TerrainHandle> terrainDraws_;
    std::array<std::vector<TerrainHandle>, kShadowCascades> terrainShadowDraws_;
    std::vector<DrawCmd> draws_;  // models
    std::vector<DrawCmd> waterDraws_;
    std::array<std::vector<DrawCmd>, kShadowCascades> shadowDraws_;  // models
    // Last frame's camera and view-projection (for occlusion tests against last frame's depth).
    std::vector<UiVertex> uiVertices_;
    Gui gui_;  // menus: pause, options, item selection
    std::vector<Gui::Action> guiActions_;
    // Shadow cascades re-render on a staggered schedule; between updates each is sampled through the matrix
    // it was drawn with, re-expressed relative to the moving camera.
    struct CascadeCache {
        glm::mat4 viewProj{1.0f};  // camera-relative, at render time
        glm::dvec3 cam{0.0};       // camera position it was rendered from
        bool valid = false;
    };
    std::array<CascadeCache, kShadowCascades> cascadeCache_{};
    uint32_t frameCounter_ = 0;
    // Temporal reprojection (TAA, clouds): last frame's unjittered view-projection and camera.
    glm::mat4 prevViewProj_{1.0f};
    glm::dvec3 prevCam_{0.0};
    bool havePrev_ = false;
    // Prototype: undo the cube-sphere grid's shear around the camera in the view matrix (see undistortMatrix).
    // On unless WORLDTHING_UNDISTORT=0; F8 toggles it.
    bool undistort_ = true;
    bool prevUnderwater_ = false;
    Weather weather_;
    // Precipitation occlusion map: re-rendered when the camera has moved far enough or it is old, and sampled
    // through the matrix it was drawn with in between (like the shadow cascades).
    struct PrecipOcclusionCache {
        glm::mat4 viewProj{1.0f};
        glm::dvec3 cam{0.0};
        uint32_t age = 0;
        bool valid = false;
    } precipOcclusion_;
    std::vector<TerrainHandle> precipCasters_;
    double weatherTime_ = 0.0;  // time_ at the last weather update
    water::Sea sea_;            // the wave set, following the wind (Water.h)
    double seaTime_ = 0.0;      // time_ at the last sea update
    std::unique_ptr<WeatherSystems> weatherSystems_;  // wind bands and storms (per world: seeded by it)
    std::unique_ptr<Lightning> lightning_;
    glm::dvec2 precipDrift_{0.0};  // the wind's drift of the rain and snow, lattice blocks (mod 64)
    double fogBase_ = 0.0;         // smoothed ground height under the camera (the fog's base)
    bool fogBaseValid_ = false;

    bool framebufferResized_ = false;
    Settings settings_;
    DisplayMode displayMode_ = DisplayMode::Windowed;  // what the window is in now
    DisplayMode lastFullMode_ = DisplayMode::Borderless;  // what F11 goes back to from windowed
    int windowedX_ = 0, windowedY_ = 0;
    bool windowedPosKnown_ = false;
    bool persistSettings_ = true;  // off in debug runs (screenshots, benchmarks): they never touch options.txt
    bool mouseCaptured_ = false;
    bool firstMouse_ = true;
    double lastCursorX_ = 0.0, lastCursorY_ = 0.0;
    double mouseDx_ = 0.0, mouseDy_ = 0.0;
    std::vector<WtInputEvent> events_;  // queued during glfwPollEvents, delivered to the scripts once per frame
    double time_ = 0.0;

    // Debug (WORLDTHING_SCREENSHOTS="seconds:path.ppm,..."): frames to save, in order; quits after the last.
    std::vector<std::pair<double, std::string>> screenshots_;
    double scriptMicros_ = 0.0;  // accumulated for the title average

    // CPU time per frame section (ms), accumulated for the title average.
    struct SectionTimes {
        double script = 0.0, player = 0.0, lod = 0.0, render = 0.0;
        double wait = 0.0, record = 0.0, gpu = 0.0;
        double frameMax = 0.0;
    };
    SectionTimes titleTimes_;
    double lastScriptMs_ = 0.0, lastPlayerMs_ = 0.0, lastLodMs_ = 0.0, lastRenderMs_ = 0.0;

    // Benchmark (WORLDTHING_BENCH=seconds): wait for the world to load, fly a fixed path, print stats, quit.
    enum class BenchState { Off, Loading, Running, Done };
    BenchState bench_ = BenchState::Off;
    double benchDuration_ = 30.0;
    bool benchStatic_ = false;  // WORLDTHING_BENCH_STATIC: measure the spawn view, standing still
    int benchCruise_ = 0;       // WORLDTHING_BENCH_CRUISE: fly straight at START_ALT (1) or sprinting (2)
    double benchTime_ = 0.0;     // seconds into the current state
    double benchLoadSeconds_ = 0.0;
    std::vector<double> benchFrameMs_;
    SectionTimes benchTotals_;
    double benchGpu_[10]{};  // upload, atmosphere, shadow, opaque, water, clouds, underwater, taa, precip, post
    double benchNodesDrawn_ = 0.0;
    double benchDraws_[3]{}, benchTriangles_[3]{};  // opaque, shadow, water (per frame, summed)
    double benchCull_[4]{};  // terrain clusters tested, occluded (GPU), nodes horizon-culled (CPU), occlusion frames
    size_t benchNodesDrawnMax_ = 0;
    PlanetLod::BuildStats benchBuilds_;
    PlanetLod::UpdateTimings benchLod_;  // summed over the run
    double benchLodMax_[4]{};            // worst frame per stage

    // Orbital state
    double orbitAngle_ = 0.0;  // planet position around the sun (radians)
    double spinAngle_ = 0.0;   // planet rotation about its own axis (radians)
    SkyBodies sky_;            // moon, stars' frame, meteors
    bool keyLightIsMoon_ = false;  // which light the shadow cascades were last drawn for
};
