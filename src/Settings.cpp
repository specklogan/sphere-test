#include "Settings.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

const char* displayModeName(DisplayMode m) {
    switch (m) {
        case DisplayMode::Borderless: return "Borderless";
        case DisplayMode::Fullscreen: return "Fullscreen";
        default: return "Windowed";
    }
}

const char* antiAliasingName(AntiAliasing a) {
    switch (a) {
        case AntiAliasing::Off: return "Off";
        case AntiAliasing::Msaa2: return "MSAA 2x";
        case AntiAliasing::Msaa4: return "MSAA 4x";
        default: return "TAA";
    }
}

const char* graphicsPresetName(GraphicsPreset p) {
    switch (p) {
        case GraphicsPreset::Low: return "Low";
        case GraphicsPreset::Medium: return "Medium";
        case GraphicsPreset::High: return "High";
        case GraphicsPreset::Ultra: return "Ultra";
        default: return "Custom";
    }
}

VideoSettings applyPreset(VideoSettings v, GraphicsPreset p) {
    switch (p) {
        case GraphicsPreset::Low:
            v.renderDistance = 5, v.shadows = 0, v.shadowDistance = 750, v.clouds = 1;
            v.antiAliasing = AntiAliasing::Off, v.bloom = false, v.particles = 0, v.water = 0;
            break;
        case GraphicsPreset::Medium:
            v.renderDistance = 6, v.shadows = 1, v.shadowDistance = 1000, v.clouds = 1;
            v.antiAliasing = AntiAliasing::Taa, v.bloom = true, v.particles = 1, v.water = 1;
            break;
        case GraphicsPreset::High: {
            const VideoSettings d;
            v.renderDistance = d.renderDistance, v.shadows = d.shadows, v.shadowDistance = d.shadowDistance;
            v.clouds = d.clouds, v.antiAliasing = d.antiAliasing, v.bloom = d.bloom, v.particles = d.particles;
            v.water = d.water;
            break;
        }
        case GraphicsPreset::Ultra:
            v.renderDistance = 10, v.shadows = 3, v.shadowDistance = 2000, v.clouds = 2;
            v.antiAliasing = AntiAliasing::Taa, v.bloom = true, v.particles = 1, v.water = 2;
            break;
        default: break;
    }
    return v;
}

GraphicsPreset presetOf(const VideoSettings& v) {
    for (GraphicsPreset p : {GraphicsPreset::Low, GraphicsPreset::Medium, GraphicsPreset::High, GraphicsPreset::Ultra})
        if (applyPreset(v, p) == v) return p;
    return GraphicsPreset::Custom;
}

namespace settings {

namespace {

int clampedInt(const std::string& value, int lo, int hi) { return std::clamp(std::atoi(value.c_str()), lo, hi); }

// Video settings keys; false when the key is not one of them.
bool loadVideo(VideoSettings& v, const std::string& key, const std::string& value) {
    if (key == "fov") v.fov = clampedInt(value, VideoSettings::kMinFov, VideoSettings::kMaxFov);
    else if (key == "renderDistance")
        v.renderDistance = clampedInt(value, VideoSettings::kMinRenderDistance, VideoSettings::kMaxRenderDistance);
    else if (key == "vsync") v.vsync = value != "0";
    else if (key == "shadows") v.shadows = clampedInt(value, 0, 3);
    else if (key == "shadowDistance")
        v.shadowDistance = clampedInt(value, VideoSettings::kMinShadowDistance, VideoSettings::kMaxShadowDistance);
    else if (key == "clouds") v.clouds = clampedInt(value, 0, 2);
    else if (key == "antiAliasing") v.antiAliasing = static_cast<AntiAliasing>(clampedInt(value, 0, 3));
    else if (key == "bloom") v.bloom = value != "0";
    else if (key == "particles") v.particles = clampedInt(value, 0, 1);
    else if (key == "water") v.water = clampedInt(value, 0, 2);
    else return false;
    return true;
}

}  // namespace

fs::path path() {
#ifdef _WIN32
    if (const char* appData = std::getenv("APPDATA"); appData && *appData)
        return fs::u8path(appData) / "WorldThing" / "options.txt";
#endif
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) return fs::path(xdg) / "WorldThing" / "options.txt";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".config" / "WorldThing" / "options.txt";
    return fs::path("options.txt");
}

Settings load() {
    Settings s;
    std::ifstream in(path());
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "display") {
            if (value == "Borderless") s.display = DisplayMode::Borderless;
            else if (value == "Fullscreen") s.display = DisplayMode::Fullscreen;
            else s.display = DisplayMode::Windowed;
        } else if (key == "windowWidth") {
            s.windowWidth = std::max(320, std::atoi(value.c_str()));
        } else if (key == "guiScale") {
            s.guiScale = std::clamp(std::atoi(value.c_str()), 0, 16);
        } else if (key == "windowHeight") {
            s.windowHeight = std::max(240, std::atoi(value.c_str()));
        } else {
            loadVideo(s.video, key, value);
        }
    }
    return s;
}

void save(const Settings& s) {
    std::error_code ec;
    fs::create_directories(path().parent_path(), ec);
    std::ofstream out(path(), std::ios::trunc);
    out << "display=" << displayModeName(s.display) << "\n"
        << "windowWidth=" << s.windowWidth << "\n"
        << "windowHeight=" << s.windowHeight << "\n"
        << "guiScale=" << s.guiScale << "\n";
    const VideoSettings& v = s.video;
    out << "fov=" << v.fov << "\n"
        << "renderDistance=" << v.renderDistance << "\n"
        << "vsync=" << (v.vsync ? 1 : 0) << "\n"
        << "shadows=" << v.shadows << "\n"
        << "shadowDistance=" << v.shadowDistance << "\n"
        << "clouds=" << v.clouds << "\n"
        << "antiAliasing=" << static_cast<int>(v.antiAliasing) << "\n"
        << "bloom=" << (v.bloom ? 1 : 0) << "\n"
        << "particles=" << v.particles << "\n"
        << "water=" << v.water << "\n";
}

}  // namespace settings
