#include "App.h"

#include "Atmosphere.h"
#include "Caves.h"
#include "Rivers.h"
#include "Shadows.h"
#include "WorldMapTool.h"
#include "WorldSave.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_access.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

// Solar system. The player lives in the planet's rotating frame, so the sun is what appears to move.
// (Sun and moon sizes: SkyBodies.h.)
constexpr double kOrbitRadius = 4.0e6;
constexpr double kOrbitPeriod = 7200.0;  // seconds per orbit (SkyBodies.cpp has a copy)
constexpr double kSpinPeriod = 1200.0;   // seconds per day
constexpr double kAxialTilt = 0.41;      // ~23.5 degrees
constexpr float kNearPlane = 0.05f;

const glm::vec3 kSunLight{1.0f, 0.95f, 0.88f};
const glm::vec3 kDaySky{0.30f, 0.52f, 0.95f};  // linear
const glm::vec3 kNightSky{0.004f, 0.006f, 0.014f};

App* appFrom(GLFWwindow* window) { return static_cast<App*>(glfwGetWindowUserPointer(window)); }

// Reversed-Z perspective with an infinite far plane: depth = near / distance. Y is flipped for Vulkan.
glm::mat4 infinitePerspective(float fovY, float aspect, float zNear) {
    const float f = 1.0f / std::tan(fovY * 0.5f);
    glm::mat4 m(0.0f);
    m[0][0] = f / aspect;
    m[1][1] = -f;
    m[2][3] = -1.0f;
    m[3][2] = zNear;
    return m;
}

float smoothstep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Debug: WORLDTHING_MOON_PHASE = 0 (new) .. 0.5 (full) .. 1 sets the moon's phase at startup.
double initialMoonPhase() {
    const char* env = std::getenv("WORLDTHING_MOON_PHASE");
    return env ? std::atof(env) : 0.3;  // waxing gibbous: up in the evening sky
}

// Prototype "undistort" view. The cube-sphere lattice is sheared (cells are parallelograms, up to 30 degrees off
// square near the cube corners). Around the camera the shear is nearly one linear map, so the view applies its
// inverse: a symmetric stretch in the tangent plane at `pos` that turns the local lattice axes square, keeping the
// up direction and the area of a block. It fades to the identity near the face edges, where the shear flips sign
// from one face to the next (no single map fits both sides), so crossing an edge does not snap the view.
glm::dmat3 undistortMatrix(const glm::dvec3& pos) {
    const glm::dvec3 up = glm::normalize(pos);
    const planet::LatticePos lp = planet::worldToLattice(pos);
    const double r = glm::length(pos);
    const glm::dvec3 eu = (planet::latticeDir(lp.face, lp.u + 0.5, lp.v) - planet::latticeDir(lp.face, lp.u - 0.5, lp.v)) * r;
    const glm::dvec3 ev = (planet::latticeDir(lp.face, lp.u, lp.v + 0.5) - planet::latticeDir(lp.face, lp.u, lp.v - 0.5)) * r;
    // Tangent basis and the lattice axes in it (columns of M).
    const glm::dvec3 t1 = glm::normalize(eu - up * glm::dot(eu, up));
    const glm::dvec3 t2 = glm::cross(up, t1);
    const glm::dmat2 M(glm::dot(eu, t1), glm::dot(eu, t2), glm::dot(ev, t1), glm::dot(ev, t2));
    // A = (M M^T)^(-1/2) * sqrt(det M): A M has orthogonal columns of equal length (A M = s R, R a rotation),
    // and A is a pure stretch (symmetric), so the view turns no more than it must.
    const glm::dmat2 S = M * glm::transpose(M);
    const double rootDet = std::sqrt(glm::determinant(S));
    const glm::dmat2 rootS = (S + glm::dmat2(rootDet)) / std::sqrt(S[0][0] + S[1][1] + 2.0 * rootDet);
    glm::dmat2 A = glm::inverse(rootS) * std::sqrt(std::abs(glm::determinant(M)));
    // Fade near face edges (lattice units from the nearest edge). WORLDTHING_UNDISTORT_EDGE=<blocks> sets the band.
    static const double band = [] {
        const char* e = std::getenv("WORLDTHING_UNDISTORT_EDGE");
        return e ? std::max(1.0, std::atof(e)) : 2048.0;
    }();
    const double N = planet::kFaceSize;
    const double edge = std::min(std::min(lp.u, N - lp.u), std::min(lp.v, N - lp.v));
    const double t = std::clamp(edge / band, 0.0, 1.0);
    const double w = t * t * (3.0 - 2.0 * t);
    A = glm::dmat2(1.0) + (A - glm::dmat2(1.0)) * w;
    // Back to 3D: identity along up, A in the tangent plane.
    glm::dmat3 W = glm::outerProduct(up, up);
    const glm::dvec3 tb[2] = {t1, t2};
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) W += A[j][i] * glm::outerProduct(tb[i], tb[j]);
    return W;
}

}  // namespace

// --- Window -------------------------------------------------------------------

Window::Window(int width, int height, const char* title) {
    if (!glfwInit()) throw std::runtime_error("Failed to initialize GLFW");
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    handle = glfwCreateWindow(width, height, title, nullptr, nullptr);
    if (!handle) {
        glfwTerminate();
        throw std::runtime_error("Failed to create window");
    }
}

Window::~Window() {
    glfwDestroyWindow(handle);
    glfwTerminate();
}

VkExtent2D Window::framebufferExtent() const {
    int w = 0, h = 0;
    glfwGetFramebufferSize(handle, &w, &h);
    return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

// --- App ----------------------------------------------------------------------

App::App()
    : window_(1600, 900, "WorldThing"),
      context_(window_.handle),
      swapchain_(context_, window_.framebufferExtent()),
      renderer_(context_, swapchain_),
      scriptCtx_{nullptr, nullptr, nullptr, window_.handle, {}, {}, {}},
      sky_(initialMoonPhase(), orbitAngle_) {
    sphereMesh_ = renderer_.uploadMesh(generateUVSphere(32, 64));
    playerModel_.init(renderer_);
    if (const char* u = std::getenv("WORLDTHING_UNDISTORT")) undistort_ = std::atoi(u) != 0;
    if (const char* shots = std::getenv("WORLDTHING_SCREENSHOTS")) {
        std::string list = shots;
        for (size_t start = 0; start < list.size();) {
            size_t end = list.find(',', start);
            if (end == std::string::npos) end = list.size();
            const std::string item = list.substr(start, end - start);
            const size_t colon = item.find(':');
            if (colon != std::string::npos)
                screenshots_.emplace_back(std::atof(item.substr(0, colon).c_str()), item.substr(colon + 1));
            start = end + 1;
        }
    }


    // How to start. Debug runs (benchmarks, screenshots of the game, spawn tests) go straight into an unsaved world
    // seeded by WORLDTHING_SEED, as before saves existed. WORLDTHING_WORLD=<folder> loads a saved world.
    // Otherwise the title screen, over its showcase world; WORLDTHING_SCREEN=title|worlds|create|edit|delete opens
    // one of the front-end screens (for screenshots).
    const char* screenEnv = std::getenv("WORLDTHING_SCREEN");
    const std::string screenName = screenEnv ? screenEnv : "";
    const bool frontEndScreen = screenName == "title" || screenName == "worlds" || screenName == "create" ||
                                screenName == "edit" || screenName == "delete";
    if (frontEndScreen) debugScreen_ = screenName;
    const char* worldEnv = std::getenv("WORLDTHING_WORLD");
    // Debug: WORLDTHING_CREATE=<name>[:<seed>] creates (and saves) a new world at start, as Create World would.
    const char* createEnv = std::getenv("WORLDTHING_CREATE");
    bool directPlay = !screenshots_.empty() || (screenEnv && !frontEndScreen);
    for (const char* var : {"WORLDTHING_PLAY", "WORLDTHING_BENCH", "WORLDTHING_SEED", "WORLDTHING_SPAWN",
                            "WORLDTHING_START_ALT", "WORLDTHING_HOVER", "WORLDTHING_TORCH_TEST", "WORLDTHING_ROOM_TEST",
                            "WORLDTHING_LOOK", "WORLDTHING_CAMERA", "WORLDTHING_ANIM_TEST", "WORLDTHING_SPAWN_AT"})
        directPlay |= std::getenv(var) != nullptr;
    if (frontEndScreen || worldEnv || createEnv) directPlay = false;

    if (directPlay) {
        WorldInfo info;
        info.name = "Debug World";  // no folder: never saved
        info.seed = worldSeed();
        enterWorld(std::make_unique<World>(renderer_, info));
        world_->spawnDir = findSpawnDirection();
        player().spawn(world_->spawnDir);
        applyDebugSetup();
        mode_ = Mode::Playing;
    } else {
        enterWorld(makeTitleWorld());
        setupTitleScene();
    }

    // The scripts start once the first world exists (their Start may already ask about the player).
    scripts_ = std::make_unique<ScriptHost>(scriptCtx_, defaultScriptDir());

    glfwSetWindowUserPointer(window_.handle, this);
    glfwSetFramebufferSizeCallback(window_.handle, onFramebufferResize);
    glfwSetMouseButtonCallback(window_.handle, onMouseButton);
    glfwSetCursorPosCallback(window_.handle, onCursorPos);
    glfwSetKeyCallback(window_.handle, onKey);
    glfwSetCharCallback(window_.handle, onChar);
    glfwSetScrollCallback(window_.handle, onScroll);
    glfwSetWindowFocusCallback(window_.handle, onWindowFocus);
    if (glfwRawMouseMotionSupported()) glfwSetInputMode(window_.handle, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);

    // Saved settings. Debug runs (screenshots, benchmarks) keep the default 1600 x 900 window so their output does
    // not depend on the player's display choice.
    settings_ = settings::load();
    if (std::getenv("WORLDTHING_SCREENSHOTS") || std::getenv("WORLDTHING_BENCH")) {
        settings_ = Settings{};
        persistSettings_ = false;
        // Debug: WORLDTHING_PRESET=low|medium|high|ultra measures a graphics preset (default: high).
        if (const char* preset = std::getenv("WORLDTHING_PRESET")) {
            const std::string p = preset;
            const GraphicsPreset g = p == "low" ? GraphicsPreset::Low : p == "medium" ? GraphicsPreset::Medium
                                   : p == "ultra" ? GraphicsPreset::Ultra : GraphicsPreset::High;
            settings_.video = applyPreset(settings_.video, g);
        }
    } else {
        glfwSetWindowSize(window_.handle, settings_.windowWidth, settings_.windowHeight);
        if (settings_.display != DisplayMode::Windowed) applyDisplayMode(settings_.display);
    }
    gui_.setDisplayMode(displayMode_);
    gui_.setWeather(static_cast<int>(weather_.override()));
    setGuiScalePreference(settings_.guiScale);
    applyVideoSettings(settings_.video, true);

    if (directPlay) {
        // Screenshot runs leave the mouse alone, so a stray mouse movement cannot turn the camera between shots.
        setMouseCaptured(screenshots_.empty());
        // Debug (WORLDTHING_SCREEN=pause|options|video|controls|items): open a menu at start, for screenshots.
        if (screenEnv) {
            const Gui::Screen s = screenName == "pause" ? Gui::Screen::Pause : screenName == "options" ? Gui::Screen::Options
                                : screenName == "video" ? Gui::Screen::VideoSettings
                                : screenName == "controls" ? Gui::Screen::Controls : screenName == "items" ? Gui::Screen::Inventory
                                                                                      : Gui::Screen::None;
            if (s == Gui::Screen::Options || s == Gui::Screen::Controls || s == Gui::Screen::VideoSettings)
                gui_.open(Gui::Screen::Pause);
            if (s == Gui::Screen::VideoSettings) gui_.open(Gui::Screen::Options);
            gui_.open(s);
            applyDebugCursor();
        }
    } else if (createEnv) {
        const std::string spec = createEnv;
        const size_t colon = spec.find(':');
        PendingLoad load;
        load.kind = PendingLoad::Kind::Create;
        load.info.name = spec.substr(0, colon);
        load.info.seed = saves::parseSeed(colon == std::string::npos ? "" : spec.substr(colon + 1));
        beginLoading(std::move(load), "Creating world", "Generating the planet");
    } else if (worldEnv) {
        PendingLoad load;
        load.kind = PendingLoad::Kind::Play;
        load.folder = worldEnv;
        beginLoading(std::move(load), "Loading world", "Reading the save");
    } else {
        beginLoading({}, "Loading", "Building the title world");
        afterLoading_ = Mode::Title;
    }
}

// Debug: WORLDTHING_GUI_CURSOR="x,y" puts the menu cursor there (framebuffer pixels), for hover screenshots.
void App::applyDebugCursor() {
    if (const char* at = std::getenv("WORLDTHING_GUI_CURSOR")) {
        double x = 0.0, y = 0.0;
        if (std::sscanf(at, "%lf,%lf", &x, &y) == 2) gui_.cursor(x, y);
    }
}

// Debug: WORLDTHING_TORCH_TEST places a ring of torches on the ground around the spawn point (also in a world
// made with WORLDTHING_CREATE, to test saving edits).
void App::placeTestTorches() {
    if (!std::getenv("WORLDTHING_TORCH_TEST")) return;
    const planet::LatticePos lp = planet::worldToLattice(player().position());
    const int ci = static_cast<int>(std::floor(lp.u)), cj = static_cast<int>(std::floor(lp.v));
    for (int n = 0; n < 8; ++n) {
        const double a = n * glm::two_pi<double>() / 8.0;
        const planet::Column c = planet::wrapColumn(lp.face, ci + static_cast<int>(std::lround(6.0 * std::cos(a))),
                                                    cj + static_cast<int>(std::lround(6.0 * std::sin(a))));
        const int h = terrain().columnHeight(c);
        if (h > planet::kSeaLevel) terrain().setBlock(c.face, c.i, c.j, h, Block::Torch);
    }
}

// The debug spawn and test setups (env vars) of a direct-play run.
void App::applyDebugSetup() {
    // Debug: WORLDTHING_CAMERA=1 (behind) or 2 (in front) starts in third person; WORLDTHING_ANIM_TEST=1 walks on
    // the spot and swings the arm every second (for screenshots of the player model).
    if (const char* view = std::getenv("WORLDTHING_CAMERA"))
        player().cameraMode = static_cast<Player::CameraMode>(std::clamp(std::atoi(view), 0, 2));
    playerModel_.animTest = std::getenv("WORLDTHING_ANIM_TEST") != nullptr;
    // Debug: WORLDTHING_SPAWN_AT=<face>:<u>:<v> spawns on that lattice column (e.g. somewhere sheared).
    if (const char* at = std::getenv("WORLDTHING_SPAWN_AT")) {
        int f = 0;
        double u = 0.0, v = 0.0;
        if (std::sscanf(at, "%d:%lf:%lf", &f, &u, &v) == 3 && f >= 0 && f < 6) player().spawn(planet::latticeDir(f, u, v));
    }
    if (const char* env = std::getenv("WORLDTHING_SPAWN")) spawnUnderground(env);
    if (const char* alt = std::getenv("WORLDTHING_START_ALT")) player().hoverAt(std::atof(alt), 1.0);
    // Debug: WORLDTHING_HOVER flies the camera this many blocks above the spawn column's ground.
    if (const char* hover = std::getenv("WORLDTHING_HOVER")) {
        const planet::LatticePos lp = planet::worldToLattice(player().position());
        const int h = terrain().columnHeight(lp.face, static_cast<int>(std::floor(lp.u)), static_cast<int>(std::floor(lp.v)));
        player().hoverAt(h + std::atof(hover), 0.0);
    }
    if (const char* pitch = std::getenv("WORLDTHING_PITCH")) player().setPitch(glm::radians(std::atof(pitch)));
    // Debug: WORLDTHING_LOOK=sun or moon turns the camera to face it (for screenshots of the sky).
    if (const char* look = std::getenv("WORLDTHING_LOOK")) {
        const glm::dvec3 cam = player().cameraPos();
        const glm::dvec3 sunLocal = sunPositionLocal();
        const SkyBodies::View sky = sky_.view(planetRotation(), planetPosition(), sunLocal, cam);
        player().lookAlong(std::string(look) == "moon" ? glm::dvec3(sky.moonDir) : glm::normalize(sunLocal - cam));
    }
    placeTestTorches();
    // Debug: WORLDTHING_ROOM_TEST builds a closed stone room (9x9 outside, 4 tall inside) around the spawn
    // point with one 1x2 doorway, to check sky light in enclosed spaces. =2 leaves out the doorway, =3 also adds a
    // torch in a corner.
    if (const char* room = std::getenv("WORLDTHING_ROOM_TEST")) {
        const planet::LatticePos lp = planet::worldToLattice(player().position());
        const int ci = static_cast<int>(std::floor(lp.u)), cj = static_cast<int>(std::floor(lp.v));
        const planet::Column centre = planet::wrapColumn(lp.face, ci, cj);
        const int floorK = terrain().columnHeight(centre);
        // The doorway goes in the wall the camera faces.
        const planet::LatticePos ahead = planet::worldToLattice(player().position() + player().lookDir() * 4.0);
        const bool doorOnU = std::abs(ahead.u - lp.u) >= std::abs(ahead.v - lp.v);
        const int doorSide = (doorOnU ? ahead.u - lp.u : ahead.v - lp.v) >= 0.0 ? 4 : -4;
        for (int dj = -4; dj <= 4; ++dj)
            for (int di = -4; di <= 4; ++di) {
                const planet::Column c = planet::wrapColumn(lp.face, ci + di, cj + dj);
                const bool wall = std::abs(di) == 4 || std::abs(dj) == 4;
                for (int k = floorK - 1; k <= floorK + 4; ++k) {
                    Block b = Block::Air;
                    if (k == floorK - 1 || k == floorK + 4 || wall) b = Block::Stone;
                    const bool door = doorOnU ? (di == doorSide && dj == 0) : (dj == doorSide && di == 0);
                    if (door && (k == floorK || k == floorK + 1) && std::atoi(room) != 2)
                        b = Block::Air;
                    terrain().setBlock(c.face, c.i, c.j, k, b);
                }
            }
        if (std::atoi(room) == 3) {
            const planet::Column c = planet::wrapColumn(lp.face, ci + 2, cj + 2);
            terrain().setBlock(c.face, c.i, c.j, floorK, Block::Torch);
        }
    }
    if (const char* bench = std::getenv("WORLDTHING_BENCH")) {
        bench_ = BenchState::Loading;
        if (std::atof(bench) > 0.0) benchDuration_ = std::atof(bench);
        // WORLDTHING_BENCH_STATIC keeps the spawn view (SPAWN, PITCH, ...) instead of flying the path.
        benchStatic_ = std::getenv("WORLDTHING_BENCH_STATIC") != nullptr;
        // WORLDTHING_BENCH_CRUISE=1 flies straight ahead at the spawn altitude (START_ALT); =2 sprints.
        if (const char* cruise = std::getenv("WORLDTHING_BENCH_CRUISE")) benchCruise_ = std::max(1, std::atoi(cruise));
        if (!std::getenv("WORLDTHING_START_ALT") && !benchStatic_) player().hoverAt(30.0, 0.15);
        player().flying = true;
    }
}

// --- Worlds -------------------------------------------------------------------

namespace {

constexpr uint32_t kTitleSeed = 1337;     // the showcase world behind the title screen
constexpr double kTitleTurnSeconds = 100.0;  // one full turn of the title camera
constexpr double kAutosaveSeconds = 300.0;

int64_t unixNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace

void App::enterWorld(std::unique_ptr<World> world) {
    world_ = std::move(world);
    scriptCtx_.terrain = &world_->terrain();
    scriptCtx_.lod = &world_->lod();
    scriptCtx_.player = &world_->player();
    // Weather follows the climate: hand the GPU the world's climate cubemap.
    renderer_.setClimate(Weather::buildClimateCube(terrain().worldMap()));
    // Everything cached from the last world's view.
    for (CascadeCache& c : cascadeCache_) c.valid = false;
    precipOcclusion_ = {};
    havePrev_ = false;
    const Weather::Override weatherOverride = weather_.override();  // the menu's choice outlives the world
    weather_ = Weather();
    if (weatherOverride != Weather::Override::None) weather_.setOverride(weatherOverride);
    weatherSystems_ = std::make_unique<WeatherSystems>(world_->info.seed);
    lightning_ = std::make_unique<Lightning>(world_->info.seed);
    fogBaseValid_ = false;
    weatherTime_ = time_;
    sea_ = water::Sea();
    seaTime_ = time_;
    autosaveTimer_ = 0.0;
    gui_.setWorldSaved(world_->saved());
}

std::unique_ptr<World> App::makeTitleWorld() {
    WorldInfo info;
    info.name = "Title";
    const char* seed = std::getenv("WORLDTHING_TITLE_SEED");
    info.seed = seed ? static_cast<uint32_t>(std::strtoul(seed, nullptr, 10)) : kTitleSeed;
    return std::make_unique<World>(renderer_, info);
}

// Sets up the title world: the morning sun held still, the camera hovering over a coast.
void App::setupTitleScene() {
    time_ = 0.0;
    orbitAngle_ = 0.0;
    spinAngle_ = 0.0;
    sky_ = SkyBodies(initialMoonPhase(), orbitAngle_);
    weatherTime_ = time_;
    sea_ = water::Sea();
    seaTime_ = time_;
    const glm::dvec3 dir = findTitleSpot();
    world_->spawnDir = dir;
    player().spawn(dir);
    // Hover clear of the highest ground nearby, so the view opens out over it.
    const glm::dvec3 up = glm::normalize(dir);
    const glm::dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 e2 = glm::cross(up, e1);
    double top = std::max(terrain().height(up), 0.0);
    for (double r : {30.0, 70.0, 120.0, 170.0})
        for (int k = 0; k < 16; ++k) {
            const double a = k * glm::two_pi<double>() / 16.0;
            top = std::max(top, terrain().height(glm::normalize(up + (std::cos(a) * e1 + std::sin(a) * e2) * (r / planet::kRadius))));
        }
    player().hoverAt(top + 28.0, 0.0);
    player().cameraMode = Player::CameraMode::FirstPerson;
    titleYaw_ = 0.6;
    updateTitleCamera(0.0);
}

// A view worth showing: land some way above the sea, with open water within a few hundred blocks (a coast),
// in the morning part of the day side.
glm::dvec3 App::findTitleSpot() const {
    const glm::dvec3 sun = glm::normalize(sunPositionLocal());
    const glm::dvec3 p1 = glm::normalize(glm::cross(sun, std::abs(sun.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 p2 = glm::cross(sun, p1);
    for (int n = 0; n < 20000; ++n) {
        const double angle = 0.55 + 0.0001 * n, azimuth = n * 2.39996;
        const glm::dvec3 dir = glm::normalize(std::cos(angle) * sun +
                                              std::sin(angle) * (std::cos(azimuth) * p1 + std::sin(azimuth) * p2));
        const double h = terrain().height(dir);
        if (h < 18.0 || h > 70.0) continue;
        // Sea in one direction, and land rising in another: a coast with hills behind it.
        bool sea = false, hills = false;
        for (int k = 0; k < 8; ++k) {
            const double a = k * glm::two_pi<double>() / 8.0;
            const glm::dvec3 off = (std::cos(a) * p1 + std::sin(a) * p2) * (220.0 / planet::kRadius);
            const double hk = terrain().height(glm::normalize(dir + off));
            sea |= hk < -6.0;
            hills |= hk > h + 25.0;
        }
        if (sea && hills) return dir;
    }
    return findSpawnDirection();
}

void App::updateTitleCamera(double dt) {
    titleYaw_ = std::fmod(titleYaw_ + dt * glm::two_pi<double>() / kTitleTurnSeconds, glm::two_pi<double>());
    const glm::dvec3 up = player().up();
    const glm::dvec3 e1 = glm::normalize(glm::cross(up, std::abs(up.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 e2 = glm::cross(up, e1);
    const double pitch = -0.2;
    player().lookAlong(std::cos(pitch) * (std::cos(titleYaw_) * e1 + std::sin(titleYaw_) * e2) + std::sin(pitch) * up);
}

void App::beginLoading(PendingLoad load, const std::string& title, const std::string& detail) {
    pending_ = std::move(load);
    mode_ = Mode::Loading;
    loadingTitle_ = title;
    loadingTime_ = 0.0;
    loadingFrames_ = 0;
    gui_.open(Gui::Screen::Loading);
    gui_.setLoading(title, detail, -1.0f);
    setMouseCaptured(false);
}

// Builds the world a loading screen is for. On failure (an unreadable save) nothing changes but the screen.
bool App::performLoad(PendingLoad& load) {
    using Kind = PendingLoad::Kind;
    if (load.kind == Kind::Play) {
        saves::LevelData level;
        saves::EditList edits;
        std::string error;
        if (!saves::readLevel(load.folder, level, error) || !saves::readEdits(load.folder, edits, error)) {
            std::fprintf(stderr, "[saves] cannot load '%s': %s\n", load.folder.c_str(), error.c_str());
            gui_.open(Gui::Screen::WorldList);
            gui_.setMessage("Could not load '" + load.folder + "': " + error);
            mode_ = Mode::Title;
            return false;
        }
        world_.reset();  // free the old world's memory and GPU buffers before building the next
        auto world = std::make_unique<World>(renderer_, level.info);
        world->terrain().importEdits(std::move(edits));
        world->spawnDir = level.spawnDir;
        world->info.lastPlayed = unixNow();
        time_ = level.time;
        orbitAngle_ = level.orbitAngle;
        spinAngle_ = level.spinAngle;
        sky_ = SkyBodies(0.0, orbitAngle_);
        sky_.setMoonAngle(level.moonAngle);
        enterWorld(std::move(world));
        player().restore(level.position, level.velocity, level.forward, level.pitch);
        player().flying = level.flying;
        player().cameraMode = static_cast<Player::CameraMode>(level.cameraMode);
        scriptCtx_.hotbar = {};
        if (level.hotbarSet) {
            scriptCtx_.hotbar.slots = level.hotbar;
            scriptCtx_.hotbar.selected = level.selected;
            scriptCtx_.hotbar.visible = true;
        }
        std::printf("[saves] loaded '%s' (seed %u, %zu edited columns)\n", level.info.name.c_str(), level.info.seed,
                    terrain().exportEdits().size());
        afterLoading_ = Mode::Playing;
    } else if (load.kind == Kind::Create) {
        WorldInfo info = load.info;
        info.folder = saves::uniqueFolder(info.name);
        info.created = info.lastPlayed = unixNow();
        info.generatorVersion = kWorldGenVersion;
        world_.reset();
        time_ = 0.0;
        orbitAngle_ = 0.0;
        spinAngle_ = 0.0;
        sky_ = SkyBodies(initialMoonPhase(), orbitAngle_);
        enterWorld(std::make_unique<World>(renderer_, info));
        world_->spawnDir = findSpawnDirection();
        player().spawn(world_->spawnDir);
        scriptCtx_.hotbar = {};  // the scripts fill in a new world's hotbar
        placeTestTorches();
        std::printf("[saves] created '%s' in '%s' (seed %u)\n", info.name.c_str(), info.folder.c_str(), info.seed);
        saveWorld();  // on disk (and in the list) from the start
        afterLoading_ = Mode::Playing;
    } else if (load.kind == Kind::Title) {
        world_.reset();
        enterWorld(makeTitleWorld());
        afterLoading_ = Mode::Title;
    }
    if (afterLoading_ == Mode::Title) setupTitleScene();
    weatherTime_ = time_;
    sea_ = water::Sea();
    seaTime_ = time_;
    return true;
}

void App::updateLoading(double dt) {
    loadingTime_ += dt;
    ++loadingFrames_;
    if (pending_.kind != PendingLoad::Kind::None) {
        if (loadingFrames_ < 2) return;  // let the loading screen show before the (blocking) build
        PendingLoad load = std::move(pending_);
        pending_ = {};
        if (!performLoad(load)) return;
        loadingTime_ = 0.0;
        return;
    }
    // Wait for the terrain around the camera, so the world appears without holes.
    const double loaded = static_cast<double>(lod().loadedNodes());
    const double waiting = static_cast<double>(lod().jobsInFlight());
    gui_.setLoading(loadingTitle_, "Building terrain", static_cast<float>(loaded / std::max(1.0, loaded + waiting)));
    if (!((lod().idle() && loadingTime_ > 0.25) || loadingTime_ > 12.0)) return;

    mode_ = afterLoading_;
    if (mode_ == Mode::Title) {
        gui_.open(Gui::Screen::Title);
        if (!debugScreen_.empty()) {  // debug: a front-end screen for screenshots
            if (debugScreen_ != "title") gui_.open(Gui::Screen::WorldList);
            if (debugScreen_ == "create") gui_.open(Gui::Screen::CreateWorld);
            if (debugScreen_ == "edit" || debugScreen_ == "delete") {
                const std::vector<WorldInfo> worlds = saves::listWorlds();
                if (!worlds.empty()) gui_.selectWorld(worlds.front().folder);
                if (debugScreen_ == "edit") gui_.open(Gui::Screen::EditWorld);
                if (debugScreen_ == "delete") gui_.open(Gui::Screen::DeleteWorld);
            }
            if (debugScreen_ == "worlds" && !saves::listWorlds().empty())
                gui_.selectWorld(saves::listWorlds().front().folder);
            debugScreen_.clear();
            applyDebugCursor();
        }
        double x, y;
        glfwGetCursorPos(window_.handle, &x, &y);
        updateGuiCursor(x, y);
        if (std::getenv("WORLDTHING_GUI_CURSOR")) applyDebugCursor();
    } else {
        setScreen(Gui::Screen::None);
        // The scripts hear about the new world first thing next frame (they re-read the hotbar).
        events_.insert(events_.begin(), WtInputEvent{WtEventWorldLoaded, 0, 0, 0});
    }
}

void App::saveWorld() {
    if (!world_ || !world_->saved()) return;
    const auto start = std::chrono::steady_clock::now();
    saves::LevelData d;
    d.info = world_->info;
    d.info.lastPlayed = unixNow();
    d.time = time_;
    d.orbitAngle = orbitAngle_;
    d.spinAngle = spinAngle_;
    d.moonAngle = sky_.moonAngle();
    const Player& p = player();
    d.position = p.position();
    d.velocity = p.velocity();
    d.forward = p.forward();
    d.pitch = p.pitch();
    d.flying = p.flying;
    d.cameraMode = static_cast<int>(p.cameraMode);
    d.hotbar = scriptCtx_.hotbar.slots;
    d.selected = scriptCtx_.hotbar.selected;
    d.hotbarSet = scriptCtx_.hotbar.visible;
    d.spawnDir = world_->spawnDir;
    try {
        const saves::EditList edits = terrain().exportEdits();
        saves::writeLevel(d);
        saves::writeEdits(d.info.folder, edits);
        world_->info.lastPlayed = d.info.lastPlayed;
        std::printf("[saves] saved '%s' (%zu edited columns) in %.1f ms\n", d.info.name.c_str(), edits.size(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        std::fflush(stdout);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[saves] saving '%s' failed: %s\n", d.info.name.c_str(), e.what());
    }
}

glm::dmat3 App::planetRotation() const {
    return glm::dmat3(glm::rotate(glm::dmat4(1.0), kAxialTilt, glm::dvec3(0, 0, 1)) *
                      glm::rotate(glm::dmat4(1.0), spinAngle_, glm::dvec3(0, 1, 0)));
}

glm::dvec3 App::planetPosition() const {
    return kOrbitRadius * glm::dvec3(std::cos(orbitAngle_), 0.0, std::sin(orbitAngle_));
}

glm::dvec3 App::sunPositionLocal() const {
    // The sun sits at the world origin; express it in the planet's rotating frame.
    return glm::transpose(planetRotation()) * (glm::dvec3(0.0) - planetPosition());
}

// A column in the morning-to-noon part of the day side: land by default, or with WORLDTHING_SPAWN=ocean
// open sea (15+ blocks deep), =shore shallow water next to a beach, or =kelp water 5-12 blocks deep.
glm::dvec3 App::findSpawnDirection() const {
    const char* env = std::getenv("WORLDTHING_SPAWN");
    const std::string mode = env ? env : "";
    double lo = 4.0, hi = 150.0;
    if (mode == "ocean") lo = -1e9, hi = -15.0;
    if (mode == "shore") lo = -2.5, hi = -0.5;
    if (mode == "kelp") lo = -12.0, hi = -5.0;  // water deep enough for kelp, shallow enough to see the floor
    const glm::dvec3 sun = glm::normalize(sunPositionLocal());
    const glm::dvec3 p1 = glm::normalize(glm::cross(sun, std::abs(sun.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0)));
    const glm::dvec3 p2 = glm::cross(sun, p1);
    // Debug: WORLDTHING_SUN_ANGLE (radians from the point under the sun) sets the time of day at spawn.
    const char* sunAngle = std::getenv("WORLDTHING_SUN_ANGLE");
    const double baseAngle = sunAngle ? std::atof(sunAngle) : 0.5;
    // A biome name (desert, jungle, badlands, swamp, taiga, ice_cap, ...): the nearest column of that biome to the
    // usual spawn point, on land (or for river, on the water of a river or lake), searching further around the
    // day side.
    // =lake: the middle of a lake.
    if (mode == "lake")
        for (int n = 0; n < 400000; ++n) {
            const double angle = baseAngle + 1.2 * n / 400000.0, azimuth = n * 2.39996;
            const glm::dvec3 dir = glm::normalize(std::cos(angle) * sun +
                                                  std::sin(angle) * (std::cos(azimuth) * p1 + std::sin(azimuth) * p2));
            if (const auto r = terrain().rivers().query(dir); r && r->lake && r->mask > 0.9) return dir;
        }
    for (int b = 0; b < static_cast<int>(Biome::Count); ++b) {
        if (mode != biomeName(static_cast<Biome>(b))) continue;
        for (int n = 0; n < 200000; ++n) {
            const double angle = baseAngle + 1.2 * n / 200000.0, azimuth = n * 2.39996;
            const glm::dvec3 dir = glm::normalize(std::cos(angle) * sun +
                                                  std::sin(angle) * (std::cos(azimuth) * p1 + std::sin(azimuth) * p2));
            const ColumnInfo c = terrain().column(dir);
            if (c.biome != static_cast<Biome>(b)) continue;
            const bool river = c.biome == Biome::River;
            if (river ? c.water <= planet::kSeaLevel : c.h < c.water) continue;
            // Well inside the biome: the same biome 150 blocks away in four directions.
            bool inside = true;
            for (int k = 0; k < 4 && inside && !river; ++k) {
                const glm::dvec3 off = (k < 2 ? p1 : p2) * ((k % 2 ? 150.0 : -150.0) / planet::kRadius);
                inside = terrain().column(glm::normalize(dir + off)).biome == c.biome;
            }
            if (inside) return dir;
        }
        std::fprintf(stderr, "[spawn] no %s found on the day side\n", mode.c_str());
    }
    for (int n = 0; n < 4000; ++n) {
        const double angle = baseAngle + 0.0002 * n, azimuth = n * 2.39996;
        const glm::dvec3 dir = glm::normalize(std::cos(angle) * sun +
                                              std::sin(angle) * (std::cos(azimuth) * p1 + std::sin(azimuth) * p2));
        const double h = terrain().height(dir);
        if (h > lo && h < hi) return dir;
    }
    return sun;
}

// Debug: WORLDTHING_SPAWN=cave puts the player on the floor of a cave (well under the surface) near the
// spawn point, =ravine at the bottom of a ravine open to the sky, =lava over a lava lake (looking down), =pool
// over the water of a flooded cave.
void App::spawnUnderground(const std::string& mode) {
    if (mode != "cave" && mode != "ravine" && mode != "lava" && mode != "pool") return;
    const planet::LatticePos lp = planet::worldToLattice(player().position());
    constexpr int T = CaveTile::kSize;
    const int ti = static_cast<int>(lp.u) / T, tj = static_cast<int>(lp.v) / T;
    // With WORLDTHING_TORCH_TEST, a torch beside the spot lights it up for screenshots.
    auto torch = [&](int i, int j, int k) {
        if (!std::getenv("WORLDTHING_TORCH_TEST")) return;
        terrain().setBlock(lp.face, i + 1, j, k, Block::Torch);
    };
    for (int ring = 0; ring <= 24; ++ring)
        for (int dy = -ring; dy <= ring; ++dy)
            for (int dx = -ring; dx <= ring; ++dx) {
                if (std::max(std::abs(dx), std::abs(dy)) != ring) continue;
                const int x = ti + dx, y = tj + dy;
                if (x < 0 || y < 0 || x >= planet::kFaceSize / T || y >= planet::kFaceSize / T) continue;
                const auto tile = terrain().caves().tile(lp.face, x, y);
                for (int n = 0; n < T * T; ++n) {
                    const CaveColumn cc = tile->column(n % T, n / T);
                    for (const CaveRun* r = cc.begin; r != cc.end; ++r) {
                        if (r->block == Block::Air && r->k0 < cc.h && !cc.at(r->k0 - 1)) {
                            const bool ok = mode == "cave" ? r->k1 - r->k0 >= 4 && r->k1 <= cc.h - 12
                                          : mode == "ravine" ? r->k1 >= cc.h && r->k1 - r->k0 >= 18 : false;
                            if (ok) {
                                player().placeAt(lp.face, x * T + n % T, y * T + n / T, r->k0);
                                torch(x * T + n % T, y * T + n / T, r->k0);
                                std::printf("spawn %s: face %d column %d %d layer %d (surface %d)\n", mode.c_str(),
                                            lp.face, x * T + n % T, y * T + n / T, r->k0, cc.h);
                                return;
                            }
                        }
                        if (mode == "pool" && r->block == Block::Water && r + 1 != cc.end && r[1].block == Block::Air &&
                            r[1].k0 == r->k1 && r[1].k1 - r[1].k0 >= 4 && r->k1 - r->k0 >= 2) {
                            player().placeAt(lp.face, x * T + n % T, y * T + n / T, r->k1 + 1);
                            torch(x * T + n % T, y * T + n / T, r->k1);
                            player().setPitch(-0.5);
                            std::printf("spawn pool: face %d column %d %d layer %d (surface %d)\n", lp.face,
                                        x * T + n % T, y * T + n / T, r->k1 + 1, cc.h);
                            return;
                        }
                        if (mode == "lava" && r->block == Block::Lava && r + 1 != cc.end && r[1].block == Block::Air &&
                            r[1].k0 == r->k1 && r[1].k1 - r[1].k0 >= 5) {
                            player().placeAt(lp.face, x * T + n % T, y * T + n / T, r->k1 + 2);
                            player().setPitch(-0.6);
                            std::printf("spawn lava: face %d column %d %d layer %d (surface %d)\n", lp.face,
                                        x * T + n % T, y * T + n / T, r->k1 + 2, cc.h);
                            return;
                        }
                    }
                }
            }
    std::printf("spawn %s: none found nearby\n", mode.c_str());
}

void App::run() {
    using Clock = std::chrono::steady_clock;
    auto last = Clock::now();
    auto titleTimer = last;
    int frames = 0;

    while (!glfwWindowShouldClose(window_.handle)) {
        glfwPollEvents();

        const auto now = Clock::now();
        const double dt = std::chrono::duration<double>(now - last).count();
        last = now;

        update(dt);
        render();
        if (bench_ != BenchState::Off) updateBench(dt);
        if (bench_ == BenchState::Done) break;

        const FrameTimings& rt = renderer_.timings();
        scriptMicros_ += scripts_->lastUpdateMicros();
        titleTimes_.script += lastScriptMs_;
        titleTimes_.player += lastPlayerMs_;
        titleTimes_.lod += lastLodMs_;
        titleTimes_.render += lastRenderMs_;
        titleTimes_.wait += rt.cpuWait;
        titleTimes_.record += rt.cpuRecord;
        titleTimes_.gpu += rt.gpuTotal();
        titleTimes_.frameMax = std::max(titleTimes_.frameMax, dt * 1000.0);
        ++frames;
        if (now - titleTimer >= std::chrono::milliseconds(500)) {
            const double seconds = std::chrono::duration<double>(now - titleTimer).count();
            char title[256];
            std::snprintf(title, sizeof(title),
                          "WorldThing | %.0f FPS | script %.1f us | alt %.1f | %s%s | nodes %zu drawn / %zu loaded | jobs %zu | %s",
                          frames / seconds, scriptMicros_ / frames, player().altitude(), player().flying ? "flying" : "walking",
                          player().thirdPerson() ? ", 3rd person" : "", lod().drawnNodes(), lod().loadedNodes(),
                          lod().jobsInFlight(), scriptCtx_.status.c_str());
            glfwSetWindowTitle(window_.handle, title);
            if (std::getenv("WORLDTHING_LOG")) {
                const planet::LatticePos lp = planet::worldToLattice(player().position());
                const SectionTimes& t = titleTimes_;
                const PlanetLod::BuildStats builds = lod().takeBuildStats();
                std::printf("%s | face %d u %.2f v %.2f\n"
                            "  frame %.2f ms avg, %.2f max | cpu: script %.2f player %.2f lod %.2f render %.2f "
                            "(wait %.2f record %.2f) | gpu %.2f (atmo %.2f shadow %.2f opaque %.2f water %.2f clouds %.2f underwater %.2f taa %.2f precip %.2f post %.2f) "
                            "| builds %u (L0 %.2f ms, all %.2f ms) | cave tiles %llu (%.2f ms avg)\n",
                            title, lp.face, lp.u, lp.v, seconds * 1000.0 / frames, t.frameMax, t.script / frames,
                            t.player / frames, t.lod / frames, t.render / frames, t.wait / frames,
                            t.record / frames, t.gpu / frames, rt.gpuAtmosphere, rt.gpuShadow, rt.gpuOpaque, rt.gpuWater,
                            rt.gpuClouds, rt.gpuUnderwater, rt.gpuTaa, rt.gpuPrecip, rt.gpuPost, builds.count[planet::kMaxLevel + 1],
                            builds.avgMs(0), builds.avgMs(planet::kMaxLevel + 1),
                            static_cast<unsigned long long>(terrain().caves().stats().tiles),
                            terrain().caves().stats().buildMs / std::max<uint64_t>(1, terrain().caves().stats().tiles));
                std::fflush(stdout);
            }
            frames = 0;
            scriptMicros_ = 0.0;
            titleTimes_ = {};
            titleTimer = now;
        }
    }
    if (persistSettings_) {
        if (displayMode_ == DisplayMode::Windowed) rememberWindowedRect();  // keep a resized window's size
        settings::save(settings_);
    }
    // Closing the window mid-game saves, as does a loaded world still waiting for its terrain.
    if (mode_ == Mode::Playing || (mode_ == Mode::Loading && pending_.kind == PendingLoad::Kind::None &&
                                   afterLoading_ == Mode::Playing))
        saveWorld();
}

void App::update(double dt) {
    if (mode_ != Mode::Playing) {
        // Front end: no scripts and no physics. The title world's clouds drift and its camera turns, with the sun
        // held still; a loading screen only waits.
        events_.clear();
        mouseDx_ = mouseDy_ = 0.0;
        lastScriptMs_ = lastPlayerMs_ = 0.0;
        if (mode_ == Mode::Loading) {
            updateLoading(dt);
        } else {
            time_ += dt;
            updateTitleCamera(dt);
            const glm::dvec3 cam = player().cameraPos();
            const glm::dvec3 up = glm::normalize(cam);
            sky_.update(dt, static_cast<float>(glm::dot(up, glm::normalize(sunPositionLocal() - cam))), up);
        }
        return;
    }
    if (gui_.pausesGame()) {
        // Paused: the world, the sky and the scripts stand still. Input goes to the menu only.
        events_.clear();
        mouseDx_ = mouseDy_ = 0.0;
        lastScriptMs_ = lastPlayerMs_ = 0.0;
        return;
    }
    scriptCtx_.hotbar.nameTimer = std::max(0.0f, scriptCtx_.hotbar.nameTimer - static_cast<float>(dt));
    orbitAngle_ = std::fmod(orbitAngle_ + dt * glm::two_pi<double>() / kOrbitPeriod, glm::two_pi<double>());
    spinAngle_ = std::fmod(spinAngle_ + dt * glm::two_pi<double>() / kSpinPeriod, glm::two_pi<double>());

    time_ += dt;
    {
        const glm::dvec3 cam = player().cameraPos();
        const glm::dvec3 up = glm::normalize(cam);
        sky_.update(dt, static_cast<float>(glm::dot(up, glm::normalize(sunPositionLocal() - cam))), up);
    }

    // Gameplay runs in C#: one managed call per frame, carrying the queued input events. The script sets
    // the player's movement input; physics then runs here.
    if (!screenshots_.empty()) mouseDx_ = mouseDy_ = 0.0;  // debug captures keep the scripted view
    const WtFrameInfo frame{
        .dt = dt,
        .time = time_,
        .mouseDx = mouseDx_,
        .mouseDy = mouseDy_,
        .events = events_.data(),
        .eventCount = static_cast<int32_t>(events_.size()),
        .mouseCaptured = mouseCaptured_ ? 1 : 0,
    };
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    const auto t0 = Clock::now();
    scriptCtx_.playerInput = {};  // stays neutral if the script fails this frame
    scripts_->update(frame);
    events_.clear();
    if (scriptCtx_.requestedScreen == 1 && !gui_.isOpen()) setScreen(Gui::Screen::Inventory);
    scriptCtx_.requestedScreen = 0;
    mouseDx_ = mouseDy_ = 0.0;
    const auto t1 = Clock::now();

    if (bench_ != BenchState::Off) {
        // The benchmark flies a fixed path: its input replaces the script's.
        PlayerInput in{};
        player().flying = true;
        if (bench_ == BenchState::Running && benchCruise_) {
            in.forward = true;
            in.sprint = benchCruise_ >= 2;
        } else if (bench_ == BenchState::Running && !benchStatic_) {
            const double f = benchTime_ / benchDuration_;
            const double radPerPixel = 0.0025;  // Player's mouse sensitivity
            if (f < 0.4) {  // low and fast over the surface, turning slowly: streaming at full speed
                in.forward = in.sprint = true;
                in.lookDx = 0.35 * dt / radPerPixel;
            } else if (f < 0.6) {  // one full turn in place: frustum culling and draw-list churn
                in.lookDx = glm::two_pi<double>() / (0.2 * benchDuration_) * dt / radPerPixel;
            } else if (f < 0.8) {  // climb towards orbit: coarse levels
                in.jump = in.forward = true;
            } else {  // dive back down: every level reloads
                in.down = player().altitude() > 40.0;
            }
        }
        scriptCtx_.playerInput = in;
    }

    player().update(dt, scriptCtx_.playerInput);
    lastScriptMs_ = ms(t0, t1);
    if (world_->saved() && (autosaveTimer_ += dt) >= kAutosaveSeconds) {
        autosaveTimer_ = 0.0;
        saveWorld();
    }
    lastPlayerMs_ = ms(t1, Clock::now());
    {
        const HotbarState& hotbar = scriptCtx_.hotbar;
        Block held = hotbar.visible ? hotbar.slots[std::clamp(hotbar.selected, 0, kHotbarSlots - 1)] : Block::Air;
        static const char* heldOverride = std::getenv("WORLDTHING_HELD");  // debug: a block id to hold
        if (heldOverride) held = static_cast<Block>(std::clamp(std::atoi(heldOverride), 0, int(Block::Count) - 1));
        playerModel_.update(dt, player(), held, swingClicked_);
        swingClicked_ = false;
    }
}

void App::updateBench(double dt) {
    benchTime_ += dt;
    if (bench_ == BenchState::Loading) {
        if (lod().idle() || benchTime_ > 60.0) {
            benchLoadSeconds_ = benchTime_;
            bench_ = BenchState::Running;
            benchTime_ = 0.0;
            lod().takeBuildStats();  // the run's build stats start now
            std::printf("BENCH loaded in %.2f s%s, running %.0f s\n", benchLoadSeconds_,
                        lod().idle() ? "" : " (timed out)", benchDuration_);
            std::fflush(stdout);
        }
        return;
    }
    if (bench_ != BenchState::Running) return;

    const FrameTimings& rt = renderer_.timings();
    benchFrameMs_.push_back(dt * 1000.0);
    benchTotals_.script += lastScriptMs_;
    benchTotals_.player += lastPlayerMs_;
    benchTotals_.lod += lastLodMs_;
    benchTotals_.render += lastRenderMs_;
    benchTotals_.wait += rt.cpuWait;
    benchTotals_.record += rt.cpuRecord;
    const double gpu[10] = {rt.gpuUpload, rt.gpuAtmosphere, rt.gpuShadow, rt.gpuOpaque,   rt.gpuWater,
                            rt.gpuClouds, rt.gpuUnderwater, rt.gpuTaa,    rt.gpuPrecip, rt.gpuPost};
    for (int i = 0; i < 10; ++i) benchGpu_[i] += gpu[i];
    const PlanetLod::UpdateTimings& lt = lod().updateTimings();
    const double stage[4] = {lt.receive, lt.walk, lt.submit, lt.evict};
    benchLod_.receive += lt.receive;
    benchLod_.walk += lt.walk;
    benchLod_.submit += lt.submit;
    benchLod_.evict += lt.evict;
    benchLod_.uploads += lt.uploads;
    for (int i = 0; i < 4; ++i) benchLodMax_[i] = std::max(benchLodMax_[i], stage[i]);
    benchNodesDrawn_ += static_cast<double>(lod().drawnNodes());
    benchDraws_[0] += rt.opaqueDraws;
    benchDraws_[1] += rt.shadowDraws;
    benchCull_[0] += rt.terrainClustersTested;
    benchCull_[1] += rt.terrainClustersOccluded;
    benchCull_[2] += static_cast<double>(lod().horizonCulled());
    benchCull_[3] += rt.occlusionPass ? 1.0 : 0.0;
    benchTriangles_[0] += static_cast<double>(rt.opaqueTriangles);
    benchTriangles_[1] += static_cast<double>(rt.shadowTriangles);
    benchDraws_[2] += rt.waterDraws;
    benchTriangles_[2] += static_cast<double>(rt.waterTriangles);
    benchNodesDrawnMax_ = std::max(benchNodesDrawnMax_, lod().drawnNodes());
    const PlanetLod::BuildStats b = lod().takeBuildStats();
    for (int l = 0; l < planet::kMaxLevel + 2; ++l) {
        benchBuilds_.totalMs[l] += b.totalMs[l];
        benchBuilds_.count[l] += b.count[l];
    }
    benchBuilds_.skipped += b.skipped;
    benchBuilds_.discarded += b.discarded;

    if (benchTime_ >= benchDuration_) {
        printBenchReport();
        bench_ = BenchState::Done;
    }
}

void App::printBenchReport() const {
    std::vector<double> sorted = benchFrameMs_;
    std::sort(sorted.begin(), sorted.end());
    const double n = static_cast<double>(sorted.size());
    auto pct = [&](double p) { return sorted.empty() ? 0.0 : sorted[std::min(sorted.size() - 1, static_cast<size_t>(p * n))]; };
    double total = 0.0;
    for (double v : sorted) total += v;
    const int all = planet::kMaxLevel + 1;
    std::printf("BENCH ---------------------------------------------------------------\n"
                "BENCH load %.2f s | %zu frames, %.1f fps avg\n"
                "BENCH frame ms: avg %.2f  p50 %.2f  p95 %.2f  p99 %.2f  max %.2f\n"
                "BENCH cpu ms/frame: script %.3f  player %.3f  lod %.3f  render %.3f (wait %.3f, record %.3f)\n"
                "BENCH lod ms/frame: receive %.3f (max %.2f)  walk %.3f (max %.2f)  submit %.3f (max %.2f)  "
                "evict %.3f (max %.2f) | %zu uploads\n"
                "BENCH gpu ms/frame: upload %.3f  atmosphere %.3f  shadow %.3f  opaque+sky %.3f  water %.3f  "
                "clouds %.3f  underwater %.3f  taa %.3f  precip %.3f  post %.3f\n"
                "BENCH nodes drawn: avg %.0f  max %zu | builds %u: L0 %.2f ms, all %.2f ms avg\n",
                benchLoadSeconds_, sorted.size(), n * 1000.0 / std::max(total, 1e-9), total / std::max(n, 1.0),
                pct(0.50), pct(0.95), pct(0.99), sorted.empty() ? 0.0 : sorted.back(),
                benchTotals_.script / n, benchTotals_.player / n, benchTotals_.lod / n, benchTotals_.render / n,
                benchTotals_.wait / n, benchTotals_.record / n, benchLod_.receive / n, benchLodMax_[0],
                benchLod_.walk / n, benchLodMax_[1], benchLod_.submit / n, benchLodMax_[2], benchLod_.evict / n,
                benchLodMax_[3], benchLod_.uploads, benchGpu_[0] / n, benchGpu_[1] / n,
                benchGpu_[2] / n, benchGpu_[3] / n, benchGpu_[4] / n, benchGpu_[5] / n, benchGpu_[6] / n,
                benchGpu_[7] / n, benchGpu_[8] / n, benchGpu_[9] / n, benchNodesDrawn_ / n, benchNodesDrawnMax_,
                benchBuilds_.count[all], benchBuilds_.avgMs(0), benchBuilds_.avgMs(all));
    std::printf("BENCH draws/frame: opaque %.0f (%.2f M tris)  shadow %.0f (%.2f M tris)  water %.0f (%.2f M tris) | "
                "jobs skipped %u, built but discarded %u\n",
                benchDraws_[0] / n, benchTriangles_[0] / n * 1e-6, benchDraws_[1] / n, benchTriangles_[1] / n * 1e-6,
                benchDraws_[2] / n, benchTriangles_[2] / n * 1e-6,
                benchBuilds_.skipped, benchBuilds_.discarded);
    std::printf("BENCH cull/frame: clusters tested %.0f, occluded %.0f (occlusion pass in %.0f%% of frames) | nodes "
                "behind the horizon %.0f\n",
                benchCull_[0] / n, benchCull_[1] / n, benchCull_[3] / n * 100.0, benchCull_[2] / n);
    std::printf("BENCH builds by level:");
    for (int l = 0; l <= planet::kMaxLevel; ++l)
        if (benchBuilds_.count[l]) std::printf("  L%d %u x %.2f ms", l, benchBuilds_.count[l], benchBuilds_.avgMs(l));
    std::printf("\n");
    std::fflush(stdout);
}

void App::render() {
    const glm::dvec3 cam = player().cameraPos();
    const glm::dvec3 up = player().up();
    const glm::dvec3 sunLocal = sunPositionLocal();
    const glm::vec3 sunDir(glm::normalize(sunLocal - cam));

    // Everything is drawn relative to the camera. The view is a rotation, times the undistort stretch W when that
    // is on: the world is drawn through W, and the camera looks along W * (true look direction) so the crosshair
    // still marks the block a ray along the true direction hits. Shadows are fitted to the unstretched view.
    const glm::dmat3 W = undistort_ ? undistortMatrix(player().position()) : glm::dmat3(1.0);
    const glm::dmat3 Winv = glm::inverse(W);
    const glm::vec3 visualDir(glm::normalize(W * player().cameraDir()));
    const glm::mat4 rigidView = glm::lookAt(glm::vec3(0.0f), glm::vec3(player().cameraDir()), glm::vec3(up));
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), visualDir, glm::vec3(up)) * glm::mat4(glm::mat3(W));
    const VkExtent2D extent = swapchain_.extent;
    const float aspect = static_cast<float>(extent.width) / static_cast<float>(extent.height);
    const float fovY = glm::radians(static_cast<float>(settings_.video.fov));
    const glm::mat4 proj = infinitePerspective(fovY, aspect, kNearPlane);

    draws_.clear();
    waterDraws_.clear();
    terrainDraws_.clear();
    for (auto& list : shadowDraws_) list.clear();
    for (auto& list : terrainShadowDraws_) list.clear();
    const auto lodStart = std::chrono::steady_clock::now();
    lod().update(cam, proj * view, terrainDraws_, waterDraws_);
    lastLodMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lodStart).count();

    // Day/night at the camera. The sky itself (and the sun's disc) is drawn by the atmosphere pass.
    const float altitude = static_cast<float>(glm::length(cam) - planet::kRadius);
    const float sunElevation = glm::dot(glm::vec3(glm::normalize(cam)), sunDir);
    const float day = smoothstep(-0.2f, 0.2f, sunElevation);

    // Moon and stars. Moonlight fades in only once the sun is down, and the moon then takes over as the key light
    // (shadow maps, cloud lighting), so the two never both cast shadows.
    namespace atmo = atmosphere;
    const SkyBodies::View sky = sky_.view(planetRotation(), planetPosition(), sunLocal, cam);
    const float moonElevation = glm::dot(glm::vec3(glm::normalize(cam)), sky.moonDir);
    const float moonFade = 1.0f - smoothstep(-0.12f, -0.05f, sunElevation);
    const glm::vec3 moonIllum = atmo::kMoonIlluminance * std::pow(sky.moonFraction, atmo::kMoonPhaseExponent) *
                                sky.moonTint * moonFade;
    const bool moonKey = sunElevation < -0.05f;
    const bool keyUp = moonKey ? moonElevation > -0.05f && moonIllum.b > 0.002f : true;
    static const bool skyDebug = std::getenv("WORLDTHING_SKY_DEBUG") != nullptr;
    if (skyDebug && frameCounter_ % 120 == 0)
        std::fprintf(stderr, "SKY sunElev %.3f moonElev %.3f frac %.3f illum %.4f key %s sunVis %.3f\n", sunElevation,
                     moonElevation, sky.moonFraction, moonIllum.b, moonKey ? "moon" : "sun", sky.sunVisible);

    // Shadow maps: only where the sun is up and the cascades still cover anything useful.
    static const bool shadowsDisabled = std::getenv("WORLDTHING_NO_SHADOWS") != nullptr;
    static const bool cloudsDisabled = std::getenv("WORLDTHING_NO_CLOUDS") != nullptr;
    // Distant face-detail fade (mesh.frag): temporarily off by default, WORLDTHING_DETAIL_FADE=1 turns it on.
    static const bool detailFadeEnabled = std::getenv("WORLDTHING_DETAIL_FADE") != nullptr;
    const bool shadows = !shadowsDisabled && settings_.video.shadows > 0 && keyUp && altitude < 5000.0f;
    if (moonKey != keyLightIsMoon_) {  // the cascades hold the other light's view: redraw them all
        for (CascadeCache& c : cascadeCache_) c.valid = false;
        keyLightIsMoon_ = moonKey;
    }
    const glm::dvec3 keyDir = moonKey ? glm::dvec3(sky.moonDir) : glm::normalize(sunLocal - cam);
    CascadeSet cascades;
    std::array<bool, kShadowCascades> renderCascade{};
    if (shadows) {
        cascades = computeCascades(cam, rigidView, fovY, aspect, keyDir, renderer_.depthClampEnabled(),
                                   renderer_.shadowMapSize(), static_cast<float>(settings_.video.shadowDistance));
        // Cascade 0 every frame, 1 every other frame, 2 and 3 every fourth frame, staggered so each frame
        // renders about the same amount. The far cascades change little from frame to frame.
        const uint32_t f = frameCounter_;
        const bool schedule[kShadowCascades] = {true, f % 2 == 0, f % 4 == 1, f % 4 == 3};
        for (int i = 0; i < kShadowCascades; ++i) {
            renderCascade[i] = schedule[i] || !cascadeCache_[i].valid;
            if (renderCascade[i]) cascadeCache_[i] = {cascades.viewProj[i], cam, true};
            else cascades.viewProj[i] = cascadeCache_[i].viewProj *
                                        glm::translate(glm::mat4(1.0f), glm::vec3(cam - cascadeCache_[i].cam));
        }
        lod().collectShadowCasters(cascades, renderCascade, terrainShadowDraws_);
        static const bool shadowStats = std::getenv("WORLDTHING_SHADOW_STATS") != nullptr;  // debug: caster counts
        if (shadowStats && frameCounter_ % 200 == 0)
            std::fprintf(stderr, "SHADOW casters %zu %zu %zu %zu | terrain nodes %zu\n", terrainShadowDraws_[0].size(),
                         terrainShadowDraws_[1].size(), terrainShadowDraws_[2].size(), terrainShadowDraws_[3].size(),
                         terrainDraws_.size());
    }

    if (!shadows)
        for (CascadeCache& c : cascadeCache_) c.valid = false;  // re-render everything when they come back

    if (mode_ != Mode::Playing) {
        // The front end shows the world only: no body, hand or crosshair.
    } else if (player().thirdPerson()) {
        const size_t first = draws_.size();
        playerModel_.drawBody(player(), cam, draws_);
        const glm::vec3 centre(player().position() + up * (Player::kHeight * 0.5) - cam);
        if (shadows)
            for (int i = 0; i < kShadowCascades; ++i)
                if (renderCascade[i] && cascades.mayCast(i, centre, static_cast<float>(Player::kHeight)))
                    shadowDraws_[i].insert(shadowDraws_[i].end(), draws_.begin() + first, draws_.end());
    } else {
        // The hand and crosshair belong to the camera, not the world: built along the visual look direction and
        // pre-multiplied by W^-1, so the undistort stretch cancels for them.
        const size_t first = draws_.size();
        const glm::dvec3 visualLook = glm::normalize(W * player().lookDir());
        playerModel_.drawViewModel(visualLook, up, draws_);
        // Crosshair: a tiny emissive dot just past the near plane.
        glm::mat4 dot = glm::translate(glm::mat4(1.0f), glm::vec3(visualLook) * 0.2f);
        dot = glm::scale(dot, glm::vec3(0.0008f));
        draws_.push_back({sphereMesh_, {dot, glm::vec4(1.0f, 1.0f, 1.0f, 1.0f)}});
        if (undistort_) {
            const glm::mat4 unstretch = glm::mat4(glm::mat3(Winv));
            for (size_t i = first; i < draws_.size(); ++i) draws_[i].push.model = unstretch * draws_[i].push.model;
        }
    }

    // Underwater the aerial perspective is off: the underwater pass fogs everything by its distance through water.
    double depthBelowSurface = 0.0;
    bool caveWater = false;
    {
        // The sea follows the wind at the camera: its direction, and how stormy the weather says it is (at least as
        // rough as the wind speed alone makes it).
        const double seaDt = time_ - seaTime_;
        seaTime_ = time_;
        const glm::dvec3 seaWind = weatherSystems_->windAt(glm::normalize(cam));
        const double rough = std::max<double>(weather_.local2().y, glm::length(seaWind) / 30.0);
        sea_.update(seaDt, cam, seaWind, rough);
        // Debug: WORLDTHING_SEA_DEBUG prints the sea state every few seconds.
        static const bool seaDebug = std::getenv("WORLDTHING_SEA_DEBUG") != nullptr;
        if (seaDebug && std::fmod(time_, 4.0) < std::fmod(time_ - seaDt, 4.0))
            std::printf("[sea] storminess %.2f (weather %.2f, wind %.1f b/s)\n", sea_.wind01(), weather_.local2().y,
                        glm::length(seaWind));
    }
    const bool underwater = water::pointUnderwater(sea_, terrain(), cam, time_, &depthBelowSurface, &caveWater);
    water::WaterUniforms waterUniforms = water::makeUniforms(sea_, cam, time_);
    waterUniforms.params.y = underwater ? 1.0f : 0.0f;
    waterUniforms.params.z = underwater ? static_cast<float>(depthBelowSurface) : 0.0f;
    waterUniforms.extra.y = underwater && caveWater ? 0.0f : 1.0f;
    {
        // Debug: WORLDTHING_WATER=low|medium|high overrides the Video Settings' water quality (benchmarks).
        static const int waterOverride = [] {
            const char* e = std::getenv("WORLDTHING_WATER");
            if (!e) return -1;
            const std::string q = e;
            return q == "low" ? 0 : q == "medium" ? 1 : 2;
        }();
        const int quality = waterOverride >= 0 ? waterOverride : std::clamp(settings_.video.water, 0, 2);
        renderer_.setWaterQuality(quality);
        waterUniforms.extra.z = static_cast<float>(quality);
    }

    // Clouds ride the zonal wind bands (WeatherSystems); on top of that the whole cell field turns slowly about a
    // fixed axis, so the cells keep changing shape as they go.
    const double cloudRadius = planet::kRadius + 0.5 * (atmo::kCloudBase + atmo::kCloudTop);
    const glm::dmat3 wind(glm::rotate(glm::dmat4(1.0), time_ * atmo::kWindSpeed / cloudRadius,
                                      glm::normalize(glm::dvec3(0.25, 1.0, 0.15))));
    auto row = [&](int r) { return glm::vec4(float(wind[0][r]), float(wind[1][r]), float(wind[2][r]), 0.0f); };

    // Aerial perspective range: to the horizon and on through the whole atmosphere behind it.
    const double alt = std::max(static_cast<double>(altitude), 0.0);
    const double R = planet::kRadius, H = atmo::kTopAltitude;
    const float apRange = static_cast<float>(std::sqrt(alt * (2.0 * R + alt)) + std::sqrt(H * (2.0 * R + H)));
    const float sunCosRadius =
        static_cast<float>(std::cos(std::asin(SkyBodies::kSunRadius / glm::length(sunLocal - cam))));
    static const bool bloomDisabled = std::getenv("WORLDTHING_NO_BLOOM") != nullptr;

    // Weather: the probe around the camera, the wind bands and storms, lightning.
    const double weatherDt = time_ - weatherTime_;
    const WeatherProbe& probe = renderer_.weatherProbe();
    weather_.update(weatherDt, probe);
    weatherTime_ = time_;
    const float sinDeclination = static_cast<float>(glm::normalize(sunLocal).y);  // the spin axis is +y
    weatherSystems_->update(weatherDt, sinDeclination, terrain().worldMap(), glm::normalize(cam),
                            weather_.override() == Weather::Override::Hurricane);
    lightning_->update(weatherDt, probe, cam, terrain());
    // Debug: WORLDTHING_LIGHTNING_TEST=<blocks> strikes the ground that far ahead of the camera every 1.5 s.
    static const char* lightningTest = std::getenv("WORLDTHING_LIGHTNING_TEST");
    if (lightningTest && std::fmod(time_, 1.5) < std::fmod(time_ - weatherDt, 1.5)) {
        const glm::dvec3 ahead = player().cameraDir() - up * glm::dot(player().cameraDir(), up);
        if (glm::length(ahead) > 1e-6)
            lightning_->strikeAt(glm::normalize(cam + glm::normalize(ahead) * std::atof(lightningTest)), terrain(), true);
    }
    static const bool weatherDebug = std::getenv("WORLDTHING_WEATHER_DEBUG") != nullptr;
    if (weatherDebug && frameCounter_ % 120 == 0) {
        const glm::vec4 w = weather_.local();
        const glm::vec4 w2 = weather_.local2();
        std::fprintf(stderr,
                     "WEATHER cover %.2f precip %.2f snow %.2f type %.2f | fog %.2f wind %.2f overhead %.2f cirrus %.2f "
                     "| sin(decl) %.2f\n",
                     w.x, w.y, w.z, w.w, w2.x, w2.y, w2.z, w2.w, glm::normalize(sunLocal).y);
    }

    FrameUniforms uniforms{
        .view = view,
        .proj = proj,
        .viewProj = proj * view,
        .sunDir = glm::vec4(sunDir, 0.0f),
        .sunColor = glm::vec4(kSunLight, 0.26f * day),  // a: ambient of open water's fog (none at night)
        .skyColor = glm::vec4(glm::mix(kNightSky, kDaySky, day), 0.0f),
        .cameraPos = glm::vec4(glm::vec3(cam), 1.0f),
        .water = waterUniforms,
        .cascadeVP = {},
        .cascadeSplits = cascades.splits,
        .cascadeTexel = cascades.texel,
        .viewport = glm::vec4(0.0f),
        .atmoRadii = glm::vec4(float(R), float(R + H), altitude, apRange),
        .rayleigh = glm::vec4(atmo::kRayleighScattering, atmo::kRayleighScaleHeight),
        .mie = glm::vec4(atmo::kMieScattering, atmo::kMieExtinction, atmo::kMieScaleHeight, atmo::kMieG),
        .ozone = glm::vec4(atmo::kOzoneAbsorption, atmo::kOzonePeakAltitude),
        .sunIllum = glm::vec4(atmo::kSunIlluminance * sky.sunVisible, sunCosRadius),
        .cloudShell = glm::vec4(atmo::kCloudBase, atmo::kCloudTop, atmo::kCloudCoverage, atmo::kCloudExtinction),
        .windRow = {row(0), row(1), row(2)},
        .cloudParams = glm::vec4(static_cast<float>(std::fmod(time_ * 0.004, 64.0)), atmo::kCloudDetailScale,
                                 atmo::kCloudShadowStrength,
                                 cloudsDisabled ? 0.0f : static_cast<float>(settings_.video.clouds)),  // 0 off, 1 fast, 2 fancy
        .misc = glm::vec4(glm::mix(atmo::kNightExposure, atmo::kDayExposure, day), float(frameCounter_++ % 4096),
                          shadows ? 1.0f : 0.0f, day),
        .detail = glm::vec4(detailFadeEnabled ? 1.0f : 0.0f, 0.0f, bloomDisabled || !settings_.video.bloom ? 0.0f : atmo::kBloomStrength,
                            atmo::kBloomThreshold),
        .torchLights = {},  // gatherTorchLights
        .celestialRow = {glm::vec4(glm::row(sky.celestialFromLocal, 0), 0.0f),
                         glm::vec4(glm::row(sky.celestialFromLocal, 1), 0.0f),
                         glm::vec4(glm::row(sky.celestialFromLocal, 2), 0.0f)},
        .moonRow = {glm::vec4(glm::row(sky.moonBodyFromLocal, 0), 0.0f),
                    glm::vec4(glm::row(sky.moonBodyFromLocal, 1), 0.0f),
                    glm::vec4(glm::row(sky.moonBodyFromLocal, 2), 0.0f)},
        .moonDir = glm::vec4(sky.moonDir, sky.moonCosRadius),
        .moonSunDir = glm::vec4(sky.moonSunDir, sky.moonFraction),
        .moonIllum = glm::vec4(moonIllum, atmo::kEarthshine * sky.earthshine),
        .moonTint = glm::vec4(sky.moonTint, 0.0f),
        .skyParams = glm::vec4(static_cast<float>(std::fmod(time_, 3600.0)), 1.0f, moonKey ? 1.0f : 0.0f, 0.0f),
        .meteors = {},
        .camHi = {},  // set below
        .camLo = {},
        .frustum = {},
        .prevViewProj = glm::mat4(1.0f),  // set below
        .taa = {},
        .prevCamDelta = {},
        .frontBands = {},  // WeatherSystems::fill
        .weatherParams = glm::vec4(static_cast<float>(std::fmod(time_ * atmo::kWeatherEvolve, 1000.0)), sinDeclination,
                                   static_cast<float>(weather_.shaderMode()), 1.0f + float(frameCounter_ % 6)),
        .weatherLocal = weather_.local(),
        .precipVP = glm::mat4(1.0f),  // set below
        .precipBox = {},
        .precipParams = {},
        .cloudBands = {},
        .bandEdges = {},
        .cyclones = {},
        .cycloneShape = {},
        .weatherLocal2 = weather_.local2(),
        .weatherExtra = {},
        .precipWind = {},
        .lightning = {},
        .lightningAmbient = {},
        .bolts = {},
    };
    weatherSystems_->fill(uniforms);
    lightning_->fill(uniforms, cam);
    if (weatherDebug && frameCounter_ % 120 == 1) {
        for (int i = 0; i < static_cast<int>(uniforms.weatherExtra.z); ++i) {
            const glm::vec4 c = uniforms.cyclones[i], s = uniforms.cycloneShape[i];
            std::fprintf(stderr, "CYCLONE %d lat %.1f strength %+.2f radius %.0f %s, %.1f deg from camera\n", i,
                         glm::degrees(std::asin(c.y)), c.w, s.x * (planet::kRadius + 1850.0), s.z > 0.5f ? "tropical" : "extratropical",
                         glm::degrees(std::acos(std::clamp(glm::dot(glm::vec3(c), glm::vec3(glm::normalize(cam))), -1.0f, 1.0f))));
        }
    }
    int meteorCount = 0;
    for (const SkyBodies::Meteor& m : sky_.meteors()) {
        if (!m.alive || meteorCount >= kMaxMeteorDraws) continue;
        uniforms.meteors[2 * meteorCount] = glm::vec4(m.start, m.age / m.duration);
        uniforms.meteors[2 * meteorCount + 1] = glm::vec4(m.end, m.brightness);
        ++meteorCount;
    }
    uniforms.skyParams.w = static_cast<float>(meteorCount);
    for (int i = 0; i < kShadowCascades; ++i) uniforms.cascadeVP[i] = cascades.viewProj[i];
    gatherTorchLights(cam, uniforms);
    // Terrain: the camera as float high + low parts (node origins likewise), and the culling inputs.
    const glm::vec3 camHi(cam);
    uniforms.camHi = glm::vec4(camHi, 0.0f);
    uniforms.camLo = glm::vec4(glm::vec3(cam - glm::dvec3(camHi)), 0.0f);
    for (int i = 0; i < 5; ++i) uniforms.frustum[i] = lod().frustumPlanes()[i];

    // Temporal reprojection. TAA jitters the projection by a sub-pixel Halton(2, 3) offset that cycles every 8
    // frames; only the uniforms' matrices are jittered (culling, LOD and shadows use the steady one).
    // History is dropped after a jump (teleport, respawn) and when the camera crosses the water surface.
    const bool jumped = !havePrev_ || glm::length(cam - prevCam_) > 64.0;
    const bool historyOk = !jumped && underwater == prevUnderwater_;
    static const float taaSharpen = [] {
        const char* env = std::getenv("WORLDTHING_TAA_SHARPEN");
        return env ? static_cast<float>(std::atof(env)) : 0.25f;
    }();
    glm::vec2 jitter(0.0f);
    if (renderer_.taaEnabled()) {
        auto halton = [](uint32_t i, uint32_t b) {
            float f = 1.0f, r = 0.0f;
            for (; i > 0; i /= b) {
                f /= static_cast<float>(b);
                r += f * static_cast<float>(i % b);
            }
            return r;
        };
        const uint32_t k = frameCounter_ % 8 + 1;
        jitter = glm::vec2((halton(k, 2) - 0.5f) * 2.0f / static_cast<float>(extent.width),
                           (halton(k, 3) - 0.5f) * 2.0f / static_cast<float>(extent.height));
        // ndc = clip.xy / w with w = -z_view: subtracting from the z column shifts ndc by +jitter.
        uniforms.proj[2][0] -= jitter.x;
        uniforms.proj[2][1] -= jitter.y;
        uniforms.viewProj = uniforms.proj * view;
    }
    uniforms.prevViewProj = havePrev_ ? prevViewProj_ : proj * view;
    uniforms.taa = glm::vec4(jitter, historyOk ? 1.0f : 0.0f, renderer_.taaEnabled() ? taaSharpen : 0.0f);
    uniforms.prevCamDelta = glm::vec4(glm::vec3(cam - prevCam_), historyOk ? 1.0f : 0.0f);
    prevViewProj_ = proj * view;
    prevCam_ = cam;
    prevUnderwater_ = underwater;
    havePrev_ = true;

    // Precipitation: nothing falls above the cloud it comes from (flying up through the rain, above the clouds, in
    // orbit). The probe already only reports it under a cloud cell.
    glm::vec4 local = weather_.local();
    const float rainBase = Weather::rainCloudBase(local.w, local.y);
    local.y *= 1.0f - smoothstep(rainBase - 60.0f, rainBase, altitude);
    uniforms.weatherLocal.y = local.y;
    uniforms.water.wind.w = std::clamp(local.y * (1.0f - local.z), 0.0f, 1.0f);  // rain (not snow) on the sea
    // Wind at the camera: the bands and storms, at least as strong as the weather's storminess says, gusting.
    const glm::vec4 local2 = weather_.local2();
    glm::dvec3 surfaceWind = weatherSystems_->windAt(glm::normalize(cam));
    {
        const double target = local2.y * 18.0;
        const double speed = glm::length(surfaceWind);
        if (speed > 1e-3 && speed < target) surfaceWind *= target / speed;
        const double gust = 1.0 + 0.25 * local2.y * (std::sin(time_ * 0.9) * 0.6 + std::sin(time_ * 2.3 + 1.7) * 0.4);
        surfaceWind *= gust;
    }
    // Lattice velocity (waterBasis holds the gradients of lattice u, v), integrated into the particles' drift.
    const glm::vec2 windLattice(static_cast<float>(glm::dot(surfaceWind, glm::dvec3(glm::vec3(waterUniforms.basisU)))),
                                static_cast<float>(glm::dot(surfaceWind, glm::dvec3(glm::vec3(waterUniforms.basisV)))));
    precipDrift_ = glm::mod(precipDrift_ + glm::dvec2(windLattice) * std::clamp(weatherDt, 0.0, 0.25), glm::dvec2(64.0));
    uniforms.precipWind = glm::vec4(glm::vec2(precipDrift_), windLattice);
    // Blizzard: snowing hard in a strong wind.
    uniforms.weatherExtra.x = local.z * smoothstep(0.45f, 0.8f, local2.y) * smoothstep(0.15f, 0.5f, local.y);
    // Fog lies on the ground: its base follows the ground under the camera (smoothed), a little below it.
    {
        const planet::LatticePos lp = planet::worldToLattice(cam);
        const double ground = std::max(terrain().columnHeight(lp.face, static_cast<int>(std::floor(lp.u)),
                                                              static_cast<int>(std::floor(lp.v))),
                                       planet::kSeaLevel);
        if (!fogBaseValid_) fogBase_ = ground;
        fogBase_ += (ground - fogBase_) * (1.0 - std::exp(-std::clamp(weatherDt, 0.0, 1.0) / 2.0));
        fogBaseValid_ = true;
        uniforms.weatherExtra.y = static_cast<float>(fogBase_ - 12.0);
        // Far above it (and in orbit) the fog is a thin layer far below: not worth the pass.
        if (altitude > fogBase_ + 3000.0) uniforms.weatherLocal2.x = 0.0f;
    }

    // Particle counts for the local rate, and the top-down occlusion map (roofs, caves).
    const bool precipitating = !underwater && local.y > 0.003f;
    // Sea spray (spray.vert): near the sea surface only. Whitecap spray and spindrift grow with the sea state; shore
    // spray needs the occlusion map (the ground's height), which is then kept even when nothing falls.
    {
        const float particleShare = settings_.video.particles == 0 ? 0.35f : 1.0f;
        const float near = underwater ? 0.0f : (1.0f - smoothstep(120.0f, 250.0f, altitude)) * particleShare;
        const float storm = waterUniforms.wind.z;
        uniforms.sprayParams = glm::vec4(std::ceil(Renderer::kSprayWhitecap * smoothstep(0.12f, 0.6f, storm) * near),
                                         altitude < 150.0f ? std::ceil(Renderer::kSprayShore * near) : 0.0f,
                                         std::ceil(Renderer::kSprayDrift * smoothstep(0.5f, 0.85f, storm) * near), 0.0f);
    }
    bool renderPrecipOcclusion = false;
    precipCasters_.clear();
    if (precipitating || uniforms.sprayParams.y > 0.0f) {
        if (precipitating) {
            const float share = std::clamp(local.y * 1.5f + 0.1f, 0.0f, 1.0f) * (settings_.video.particles == 0 ? 0.35f : 1.0f);
            uniforms.precipParams = glm::vec4(std::ceil(Renderer::kPrecipInner * share), std::ceil(Renderer::kPrecipOuter * share),
                                              local.y, std::ceil(Renderer::kPrecipSplashes * share));
        }
        // The box anchor: the camera's lattice (u, v) (the water uniforms' wrapped values) and altitude.
        uniforms.precipBox = glm::vec4(std::fmod(waterUniforms.basisU.w, 64.0f), std::fmod(waterUniforms.basisV.w, 64.0f),
                                       altitude, 1.0f);
        ++precipOcclusion_.age;
        if (!precipOcclusion_.valid || precipOcclusion_.age > 30 || glm::length(cam - precipOcclusion_.cam) > 24.0) {
            // Orthographic, looking down the planet's up from 150 blocks above, 160 x 160 blocks around the camera.
            const glm::vec3 upF(up);
            const glm::vec3 side =
                glm::normalize(glm::cross(upF, std::abs(upF.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
            const glm::mat4 look = glm::lookAt(upF * 150.0f, glm::vec3(0.0f), side);
            precipOcclusion_ = {glm::orthoRH_ZO(-80.0f, 80.0f, -80.0f, 80.0f, 0.0f, 400.0f) * look, cam, 0, true};
            lod().collectNear(120.0f, precipCasters_);
            renderPrecipOcclusion = true;
        }
        uniforms.precipVP = precipOcclusion_.viewProj *
                            glm::translate(glm::mat4(1.0f), glm::vec3(cam - precipOcclusion_.cam));
    } else {
        precipOcclusion_.valid = false;  // stale by the time it rains again
    }

    uiVertices_.clear();
    if (mode_ == Mode::Playing && gui_.screen() != Gui::Screen::Inventory)  // the item selection has its own row
        buildHotbar(scriptCtx_.hotbar, extent.width, extent.height, uiVertices_);
    gui_.build(extent.width, extent.height, scriptCtx_.hotbar, uiVertices_);

    bool lastShot = false;
    if (!screenshots_.empty() && glfwGetTime() >= screenshots_.front().first) {
        renderer_.requestCapture(screenshots_.front().second);
        screenshots_.erase(screenshots_.begin());
        lastShot = screenshots_.empty();
    }

    const auto renderStart = std::chrono::steady_clock::now();
    FrameDrawLists lists{terrainDraws_, {}, draws_, waterDraws_, {}, renderCascade, uiVertices_, precipCasters_,
                         renderPrecipOcclusion, shadows ? glm::vec3(keyDir) : glm::vec3(0.0f)};
    for (int i = 0; i < kShadowCascades; ++i) {
        lists.shadow[i] = shadowDraws_[i];
        lists.terrainShadow[i] = terrainShadowDraws_[i];
    }
    const bool presented = renderer_.drawFrame(uniforms, lists);
    lastRenderMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - renderStart).count();
    if (lastShot) glfwSetWindowShouldClose(window_.handle, GLFW_TRUE);
    if (!presented || framebufferResized_) {
        framebufferResized_ = false;
        recreateSwapchain();
    }
}

// The torches nearest the camera, as point lights. Each flickers a little on its own phase.
void App::gatherTorchLights(const glm::dvec3& cam, FrameUniforms& uniforms) const {
    constexpr double kReach = 13.0 + 96.0;  // light range plus how far lit surfaces stay worth drawing lit
    struct Light {
        double dist2;
        glm::vec3 rel;
        float phase;
        float strength = 1.0f;
    };
    std::vector<Light> lights;
    for (const Terrain::TorchCell& t : terrain().torches()) {
        // The flame: the top of the stick (10/16 of a block up).
        const glm::dvec3 rel = planet::latticeToWorld(t[0], t[1] + 0.5, t[2] + 0.5, t[3] + 0.6) - cam;
        const double d2 = glm::dot(rel, rel);
        if (d2 > kReach * kReach) continue;
        const uint32_t hash = static_cast<uint32_t>(t[1] * 73856093) ^ static_cast<uint32_t>(t[2] * 19349663) ^
                              static_cast<uint32_t>(t[3] * 83492791);
        lights.push_back({d2, glm::vec3(rel), static_cast<float>(hash % 1000) * 0.00628f});
    }
    // A torch (or lava) in the hand lights the way, as a light that is always kept: distance 0 sorts it first.
    if (const float held = mode_ == Mode::Playing ? playerModel_.heldLight() : 0.0f; held > 0.0f)
        lights.push_back({-1.0, glm::vec3(playerModel_.handPosition(player()) - cam), 0.0f, held});
    const size_t n = std::min(lights.size(), static_cast<size_t>(kMaxTorchLights));
    std::partial_sort(lights.begin(), lights.begin() + static_cast<std::ptrdiff_t>(n), lights.end(),
                      [](const Light& a, const Light& b) { return a.dist2 < b.dist2; });
    const float t = static_cast<float>(std::fmod(time_, 1000.0));
    for (size_t i = 0; i < n; ++i) {
        const float p = lights[i].phase;
        const float flicker = 0.92f + 0.05f * std::sin(t * 9.1f + p) + 0.03f * std::sin(t * 23.7f + p * 3.0f);
        uniforms.torchLights[i] = glm::vec4(lights[i].rel, flicker * lights[i].strength);
    }
    uniforms.detail.y = static_cast<float>(n);
}

GLFWmonitor* App::currentMonitor() const {
    if (GLFWmonitor* m = glfwGetWindowMonitor(window_.handle)) return m;
    int wx, wy, ww, wh;
    glfwGetWindowPos(window_.handle, &wx, &wy);
    glfwGetWindowSize(window_.handle, &ww, &wh);
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    GLFWmonitor* best = glfwGetPrimaryMonitor();
    long bestArea = 0;
    for (int i = 0; i < count; ++i) {
        const GLFWvidmode* vm = glfwGetVideoMode(monitors[i]);
        if (!vm) continue;
        int mx, my;
        glfwGetMonitorPos(monitors[i], &mx, &my);
        const long w = std::max(0, std::min(wx + ww, mx + vm->width) - std::max(wx, mx));
        const long h = std::max(0, std::min(wy + wh, my + vm->height) - std::max(wy, my));
        if (w * h > bestArea) bestArea = w * h, best = monitors[i];
    }
    return best;
}

void App::rememberWindowedRect() {
    glfwGetWindowPos(window_.handle, &windowedX_, &windowedY_);
    glfwGetWindowSize(window_.handle, &settings_.windowWidth, &settings_.windowHeight);
    windowedPosKnown_ = true;
}

void App::applyDisplayMode(DisplayMode mode) {
    GLFWwindow* w = window_.handle;
    if (displayMode_ == DisplayMode::Windowed) rememberWindowedRect();
    GLFWmonitor* monitor = currentMonitor();
    const GLFWvidmode* vm = monitor ? glfwGetVideoMode(monitor) : nullptr;
    if (!vm) return;
    int mx, my;
    glfwGetMonitorPos(monitor, &mx, &my);
    switch (mode) {
        case DisplayMode::Windowed: {
            if (!windowedPosKnown_) {  // started fullscreen: centre the window on the monitor
                windowedX_ = mx + (vm->width - settings_.windowWidth) / 2;
                windowedY_ = my + (vm->height - settings_.windowHeight) / 2;
            }
            glfwSetWindowMonitor(w, nullptr, windowedX_, windowedY_, settings_.windowWidth, settings_.windowHeight,
                                 GLFW_DONT_CARE);
            glfwSetWindowAttrib(w, GLFW_DECORATED, GLFW_TRUE);
            break;
        }
        case DisplayMode::Borderless:
            // An undecorated window exactly covering the monitor; the compositor and alt-tab behave as for any window.
            glfwSetWindowAttrib(w, GLFW_DECORATED, GLFW_FALSE);
            glfwSetWindowMonitor(w, nullptr, mx, my, vm->width, vm->height, GLFW_DONT_CARE);
            break;
        case DisplayMode::Fullscreen:
            // The window manager's fullscreen state at the monitor's current mode (no resolution change).
            glfwSetWindowMonitor(w, monitor, 0, 0, vm->width, vm->height, vm->refreshRate);
            break;
    }
    displayMode_ = mode;
    if (mode != DisplayMode::Windowed) lastFullMode_ = mode;
    settings_.display = mode;
    if (persistSettings_) settings::save(settings_);
    gui_.setDisplayMode(mode);
    framebufferResized_ = true;
}

// Applies settings_.video, rebuilding only what changed from old (everything, with force). The cheap ones (FOV,
// shadow distance, clouds, bloom, particles) are read straight from settings_.video every frame.
void App::applyVideoSettings(const VideoSettings& old, bool force) {
    const VideoSettings& v = settings_.video;
    gui_.setVideoSettings(v);
    PlanetLod::setSplitFactor(v.lodSplitFactor());
    if (force || v.vsync != old.vsync) {
        swapchain_.vsync = v.vsync;
        if (!force || !v.vsync) framebufferResized_ = true;  // recreate the swapchain with the new present mode
    }
    if (v.shadows > 0 && (force || v.shadowMapSize() != renderer_.shadowMapSize())) {
        renderer_.setShadowMapSize(v.shadowMapSize());
        for (CascadeCache& c : cascadeCache_) c.valid = false;  // the new map holds nothing yet
    }
    if (v.shadowDistance != old.shadowDistance || v.fov != old.fov)
        for (CascadeCache& c : cascadeCache_) c.valid = false;  // cached cascades were fitted to the old values
    if (force || v.antiAliasing != old.antiAliasing) renderer_.setAntiAliasing(v.antiAliasing);
}

void App::recreateSwapchain() {
    VkExtent2D extent = window_.framebufferExtent();
    while (extent.width == 0 || extent.height == 0) {  // minimized: wait until visible again
        glfwWaitEvents();
        extent = window_.framebufferExtent();
    }
    swapchain_.recreate(extent);
    renderer_.onSwapchainRecreated();
}

void App::setMouseCaptured(bool captured) {
    mouseCaptured_ = captured;
    firstMouse_ = true;
    glfwSetInputMode(window_.handle, GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
}

void App::setScreen(Gui::Screen screen) {
    gui_.open(screen);
    // Menus free the cursor; closing them hands it back to the game (debug captures never take it).
    setMouseCaptured(screen == Gui::Screen::None && mode_ == Mode::Playing && screenshots_.empty() &&
                     bench_ == BenchState::Off);
    if (screen != Gui::Screen::None) {
        double x, y;
        glfwGetCursorPos(window_.handle, &x, &y);
        updateGuiCursor(x, y);
    }
}

void App::applyGuiActions() {
    // Handling one can queue more (setScreen moves the GUI cursor): those wait for the next call.
    std::vector<Gui::Action> actions;
    actions.swap(guiActions_);
    for (const Gui::Action& a : actions) {
        switch (a.kind) {
            case Gui::Action::Kind::Resume:
                if (mode_ == Mode::Playing) setScreen(Gui::Screen::None);
                break;
            case Gui::Action::Kind::Quit: glfwSetWindowShouldClose(window_.handle, GLFW_TRUE); break;
            case Gui::Action::Kind::PlayWorld: {
                PendingLoad load;
                load.kind = PendingLoad::Kind::Play;
                load.folder = a.folder;
                beginLoading(std::move(load), "Loading world", "Reading the save");
                break;
            }
            case Gui::Action::Kind::CreateWorld: {
                PendingLoad load;
                load.kind = PendingLoad::Kind::Create;
                load.info.name = a.name;
                load.info.seed = saves::parseSeed(a.seedText);
                load.info.mode = a.mode;
                beginLoading(std::move(load), "Creating world", "Generating the planet");
                break;
            }
            case Gui::Action::Kind::QuitToTitle: {
                saveWorld();
                PendingLoad load;
                load.kind = PendingLoad::Kind::Title;
                beginLoading(std::move(load), world_->saved() ? "Saving world" : "Leaving world",
                             "Returning to the title screen");
                break;
            }
            case Gui::Action::Kind::SetGuiScale:
                setGuiScalePreference(a.slot);
                settings_.guiScale = a.slot;
                if (persistSettings_) settings::save(settings_);
                break;
            case Gui::Action::Kind::SetDisplayMode: applyDisplayMode(static_cast<DisplayMode>(a.slot)); break;
            case Gui::Action::Kind::SetWeather: weather_.setOverride(static_cast<Weather::Override>(a.slot)); break;
            case Gui::Action::Kind::SetVideo: {
                const VideoSettings old = settings_.video;
                settings_.video = a.video;
                applyVideoSettings(old, false);
                if (persistSettings_) settings::save(settings_);
                break;
            }
            case Gui::Action::Kind::SetHotbar:  // the scripts own the hotbar: they decide what the pick does
                events_.push_back({WtEventHotbarSet, static_cast<int32_t>(a.block), GLFW_PRESS, a.slot});
                break;
        }
    }
    
}

// GLFW reports the cursor in window coordinates; the GUI is laid out in framebuffer pixels (they differ on
// high-DPI displays).
void App::updateGuiCursor(double windowX, double windowY) {
    int ww = 0, wh = 0, fw = 0, fh = 0;
    glfwGetWindowSize(window_.handle, &ww, &wh);
    glfwGetFramebufferSize(window_.handle, &fw, &fh);
    gui_.cursor(ww > 0 ? windowX * fw / ww : windowX, wh > 0 ? windowY * fh / wh : windowY, &guiActions_);
}

// --- Input callbacks ----------------------------------------------------------

void App::onFramebufferResize(GLFWwindow* window, int, int) { appFrom(window)->framebufferResized_ = true; }

void App::onMouseButton(GLFWwindow* window, int button, int action, int mods) {
    App* app = appFrom(window);
    if (app->gui_.isOpen()) {
        app->gui_.mouseButton(button, action, app->scriptCtx_.hotbar, app->guiActions_);
        app->applyGuiActions();
        return;
    }
    if (!app->mouseCaptured_) {
        if (action == GLFW_PRESS) app->setMouseCaptured(true);  // the click that recaptures is not gameplay
        return;
    }
    if (action == GLFW_PRESS && (button == GLFW_MOUSE_BUTTON_LEFT || button == GLFW_MOUSE_BUTTON_RIGHT))
        app->swingClicked_ = true;  // the player model swings its arm (presentation only: the scripts decide the edit)
    app->events_.push_back({WtEventMouseButton, button, action, mods});
}

void App::onCursorPos(GLFWwindow* window, double x, double y) {
    App* app = appFrom(window);
    if (app->mouseCaptured_ && !app->firstMouse_) {
        app->mouseDx_ += x - app->lastCursorX_;
        app->mouseDy_ += y - app->lastCursorY_;
    }
    app->firstMouse_ = false;
    app->lastCursorX_ = x;
    app->lastCursorY_ = y;
    if (app->gui_.isOpen()) {
        app->updateGuiCursor(x, y);
        app->applyGuiActions();  // a dragged video slider applies live
    }
}

void App::onScroll(GLFWwindow* window, double, double dy) {
    App* app = appFrom(window);
    if (app->gui_.isOpen()) {
        app->gui_.scroll(dy, app->guiActions_);
        app->applyGuiActions();
        return;
    }
    if (!app->mouseCaptured_ || dy == 0.0) return;
    app->events_.push_back({WtEventScroll, dy > 0.0 ? 1 : -1, GLFW_PRESS, 0});
}

void App::onKey(GLFWwindow* window, int key, int, int action, int mods) {
    App* app = appFrom(window);
    // F11: windowed <-> the last fullscreen mode (borderless at first), in menus too.
    if (key == GLFW_KEY_F11 && action == GLFW_PRESS) {
        app->applyDisplayMode(app->displayMode_ == DisplayMode::Windowed ? app->lastFullMode_ : DisplayMode::Windowed);
        return;
    }
    // While a menu is open it gets the keys; the game sees none of them.
    if (app->gui_.isOpen()) {
        app->gui_.key(key, action, mods, app->scriptCtx_.hotbar, app->guiActions_);
        app->applyGuiActions();
        return;
    }
    // Escape (the pause menu) is a platform concern and stays here; everything else is gameplay.
    if (app->mode_ != Mode::Playing) return;
    if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS) {
        app->setScreen(Gui::Screen::Pause);
        return;
    }
    if (key == GLFW_KEY_F8 && action == GLFW_PRESS) {  // prototype: undistort view on/off
        app->undistort_ = !app->undistort_;
        std::printf("undistort view %s\n", app->undistort_ ? "on" : "off");
        std::fflush(stdout);
        return;
    }
    app->events_.push_back({WtEventKey, key, action, mods});
}

// Losing focus (alt-tab) pauses, as in Minecraft.
void App::onWindowFocus(GLFWwindow* window, int focused) {
    App* app = appFrom(window);
    if (!focused && app->mode_ == Mode::Playing && !app->gui_.isOpen() && app->mouseCaptured_)
        app->setScreen(Gui::Screen::Pause);
}

void App::onChar(GLFWwindow* window, unsigned codepoint) {
    App* app = appFrom(window);
    if (app->gui_.isOpen()) app->gui_.character(codepoint);
}
