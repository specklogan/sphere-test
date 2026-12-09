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

namespace settings {

fs::path path() {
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
}

}  // namespace settings
