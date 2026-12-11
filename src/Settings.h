#pragma once

#include <filesystem>

// Player settings that outlive a session, kept in %APPDATA%\WorldThing\options.txt on Windows, else
// $XDG_CONFIG_HOME/WorldThing/options.txt (else ~/.config/WorldThing/options.txt), as key=value lines. Unknown keys are ignored and missing ones keep their
// defaults, so old and new files both load.
enum class DisplayMode {
    Windowed,    // a normal decorated window
    Borderless,  // an undecorated window covering the whole monitor ("fullscreen windowed"): alt-tab friendly
    Fullscreen,  // the window manager's fullscreen state on the monitor, at its current resolution
};
const char* displayModeName(DisplayMode m);  // "Windowed", "Borderless", "Fullscreen"

enum class AntiAliasing { Off, Taa, Msaa2, Msaa4 };
const char* antiAliasingName(AntiAliasing a);  // "Off", "TAA", "MSAA 2x", "MSAA 4x"

// The Video Settings screen. The defaults are the "High" preset.
struct VideoSettings {
    int fov = 70;              // vertical, degrees (kMinFov .. kMaxFov)
    int renderDistance = 8;    // LOD detail: terrain nodes split within renderDistance / 4 node widths
    bool vsync = true;
    int shadows = 2;           // 0 off, 1 low (1024), 2 medium (2048), 3 high (4096 texels per cascade)
    int shadowDistance = 1500; // blocks the last shadow cascade reaches
    int clouds = 2;            // 0 off, 1 fast, 2 fancy
    AntiAliasing antiAliasing = AntiAliasing::Taa;
    bool bloom = true;
    int particles = 1;         // rain and snow (and sea spray): 0 fewer, 1 all
    int water = 2;             // 0 low (detail waves), 1 medium (+ lasting foam, slicks), 2 high (+ reflections, refraction)

    static constexpr int kMinFov = 50, kMaxFov = 110;
    static constexpr int kMinRenderDistance = 4, kMaxRenderDistance = 12;
    static constexpr int kMinShadowDistance = 500, kMaxShadowDistance = 3000, kShadowDistanceStep = 250;

    double lodSplitFactor() const { return renderDistance / 4.0; }
    unsigned shadowMapSize() const { return shadows <= 1 ? 1024u : shadows == 2 ? 2048u : 4096u; }

    bool operator==(const VideoSettings&) const = default;
};

// Graphics presets: they set everything but the FOV and vsync. Custom is any other combination.
enum class GraphicsPreset { Low, Medium, High, Ultra, Custom };
const char* graphicsPresetName(GraphicsPreset p);
GraphicsPreset presetOf(const VideoSettings& v);
VideoSettings applyPreset(VideoSettings v, GraphicsPreset p);  // keeps v's FOV and vsync

struct Settings {
    DisplayMode display = DisplayMode::Windowed;
    int windowWidth = 1600, windowHeight = 900;  // the windowed size, restored when leaving fullscreen
    int guiScale = 0;  // 0 = automatic (the largest that fits), else that whole number
    VideoSettings video;
};

namespace settings {
std::filesystem::path path();
Settings load();
void save(const Settings& s);  // best effort: a settings file that cannot be written is not an error
}  // namespace settings
