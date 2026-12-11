#include "Paths.h"

#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace paths {
namespace {

// The directory holding the running executable, or empty if it cannot be resolved.
const fs::path& exeDir() {
    static const fs::path dir = [] {
#ifdef _WIN32
        wchar_t buf[32768];
        const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        return (n == 0 || n >= std::size(buf)) ? fs::path() : fs::path(buf).parent_path();
#else
        std::error_code ec;
        const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
        return ec ? fs::path() : exe.parent_path();
#endif
    }();
    return dir;
}

// <exe dir>/<name>/ when the package ships it, else the build-time fallback.
std::string resolve(const char* name, const char* fallback) {
    if (!exeDir().empty()) {
        std::error_code ec;
        const fs::path local = exeDir() / name;
        if (fs::is_directory(local, ec)) return local.string() + "/";
    }
    return fallback;
}

}  // namespace

std::string shaderDir() {
    static const std::string dir = resolve("shaders", SHADER_DIR);
    return dir;
}

std::string scriptDir() {
    if (const char* env = std::getenv("WORLDTHING_SCRIPT_DIR"); env && *env) {
        std::string s = env;
        if (s.back() != '/') s += '/';
        return s;
    }
    static const std::string dir = resolve("scripts", SCRIPT_DIR);
    return dir;
}

std::string textureDir() {
    static const std::string dir = resolve("textures", TEXTURE_DIR);
    return dir;
}

std::string bundledDotnetRoot() {
    if (exeDir().empty()) return {};
    std::error_code ec;
    const fs::path root = exeDir() / "dotnet";
    return fs::is_directory(root / "host" / "fxr", ec) ? root.string() : std::string();
}

}  // namespace paths
