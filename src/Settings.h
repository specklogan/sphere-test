#pragma once

#include <filesystem>

// Player settings that outlive a session, kept in $XDG_CONFIG_HOME/WorldThing/options.txt (else
// ~/.config/WorldThing/options.txt) as key=value lines. Unknown keys are ignored and missing ones keep their
// defaults, so old and new files both load.
enum class DisplayMode {
    Windowed,    // a normal decorated window
    Borderless,  // an undecorated window covering the whole monitor ("fullscreen windowed"): alt-tab friendly
    Fullscreen,  // the window manager's fullscreen state on the monitor, at its current resolution
};
const char* displayModeName(DisplayMode m);  // "Windowed", "Borderless", "Fullscreen"

struct Settings {
    DisplayMode display = DisplayMode::Windowed;
    int windowWidth = 1600, windowHeight = 900;  // the windowed size, restored when leaving fullscreen
    int guiScale = 0;  // 0 = automatic (the largest that fits), else that whole number
};

namespace settings {
std::filesystem::path path();
Settings load();
void save(const Settings& s);  // best effort: a settings file that cannot be written is not an error
}  // namespace settings
