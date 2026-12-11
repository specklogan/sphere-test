#include "ScriptHost.h"

#include "Paths.h"

#include <coreclr_delegates.h>
#include <hostfxr.h>
#include <nethost.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

namespace {

std::string hexCode(int32_t rc) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08x", static_cast<uint32_t>(rc));
    return buf;
}

// hostfxr takes char_t strings: wchar_t on Windows, char (UTF-8) elsewhere.
#ifdef _WIN32
#define STR(s) L##s
using HostString = std::wstring;
HostString toHost(const std::string& s) { return std::filesystem::u8path(s).wstring(); }
void* openLibrary(const char_t* path) { return reinterpret_cast<void*>(LoadLibraryW(path)); }
void* librarySymbol(void* lib, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
}
std::string libraryError() { return "error " + std::to_string(GetLastError()); }
#else
#define STR(s) s
using HostString = std::string;
HostString toHost(const std::string& s) { return s; }
void* openLibrary(const char_t* path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
void* librarySymbol(void* lib, const char* name) { return dlsym(lib, name); }
std::string libraryError() { return dlerror(); }
#endif

template <typename Fn>
Fn loadSymbol(void* lib, const char* name) {
    void* sym = librarySymbol(lib, name);
    if (!sym) throw std::runtime_error(std::string("hostfxr is missing ") + name);
    return reinterpret_cast<Fn>(sym);
}

}  // namespace

std::string defaultScriptDir() { return paths::scriptDir(); }

ScriptHost::ScriptHost(ScriptContext& ctx, const std::string& scriptDir) {
    namespace fs = std::filesystem;
    const std::string engineDll = scriptDir + "WorldThing.Engine.dll";
    const std::string runtimeConfig = scriptDir + "WorldThing.Engine.runtimeconfig.json";
    if (!fs::exists(engineDll) || !fs::exists(runtimeConfig)) {
        throw std::runtime_error("C# scripts not found in " + scriptDir +
                                 " (build the 'scripts' target, or set WORLDTHING_SCRIPT_DIR)");
    }

    // 1. Locate and load hostfxr: a runtime bundled next to the executable (packaged builds), else the
    //    installed .NET runtime.
    const HostString bundledRoot = toHost(paths::bundledDotnetRoot());
    get_hostfxr_parameters fxrParams{sizeof(get_hostfxr_parameters), nullptr,
                                     bundledRoot.empty() ? nullptr : bundledRoot.c_str()};
    char_t hostfxrPath[4096];
    size_t pathSize = sizeof(hostfxrPath) / sizeof(char_t);
    if (const int rc = get_hostfxr_path(hostfxrPath, &pathSize, &fxrParams); rc != 0) {
        throw std::runtime_error("Could not find the .NET runtime (get_hostfxr_path " + hexCode(rc) +
                                 "). Install the .NET 10 runtime or set DOTNET_ROOT.");
    }
    void* lib = openLibrary(hostfxrPath);
    if (!lib) throw std::runtime_error("Failed to load hostfxr: " + libraryError());
    // The runtime cannot be unloaded once started, so lib is intentionally never dlclose'd.

    auto initForConfig = loadSymbol<hostfxr_initialize_for_runtime_config_fn>(lib, "hostfxr_initialize_for_runtime_config");
    auto getDelegate = loadSymbol<hostfxr_get_runtime_delegate_fn>(lib, "hostfxr_get_runtime_delegate");
    auto close = loadSymbol<hostfxr_close_fn>(lib, "hostfxr_close");

    // 2. Start the runtime from the engine assembly's runtimeconfig.
    const hostfxr_initialize_parameters initParams{sizeof(hostfxr_initialize_parameters), nullptr, bundledRoot.c_str()};
    hostfxr_handle handle = nullptr;
    if (const int rc = initForConfig(toHost(runtimeConfig).c_str(), bundledRoot.empty() ? nullptr : &initParams, &handle); rc != 0 || !handle) {
        if (handle) close(handle);
        throw std::runtime_error("Failed to start the .NET runtime (" + hexCode(rc) + ") from " + runtimeConfig);
    }
    load_assembly_and_get_function_pointer_fn loadAssembly = nullptr;
    const int rc = getDelegate(handle, hdt_load_assembly_and_get_function_pointer, reinterpret_cast<void**>(&loadAssembly));
    close(handle);
    if (rc != 0 || !loadAssembly) throw std::runtime_error("hostfxr_get_runtime_delegate failed (" + hexCode(rc) + ")");

    // 3. Bind the managed entry point.
    WtInitializeFn initialize = nullptr;
    if (const int r = loadAssembly(toHost(engineDll).c_str(), STR("WorldThing.Host, WorldThing.Engine"), STR("Initialize"),
                                   UNMANAGEDCALLERSONLY_METHOD, nullptr, reinterpret_cast<void**>(&initialize));
        r != 0 || !initialize) {
        throw std::runtime_error("Failed to bind WorldThing.Host.Initialize (" + hexCode(r) + ")");
    }

    // 4. Exchange tables and let the managed side load the game scripts.
    api_ = makeNativeApi(ctx);
    callbacks_.version = kScriptApiVersion;
    callbacks_.structSize = sizeof(WtManagedCallbacks);
    if (const int r = initialize(&api_, &callbacks_, scriptDir.c_str()); r != 0) {
        throw std::runtime_error("C# engine initialisation failed (code " + std::to_string(r) + "); see the log above");
    }
    if (callbacks_.version != kScriptApiVersion || callbacks_.structSize != sizeof(WtManagedCallbacks) ||
        !callbacks_.update || !callbacks_.shutdown) {
        throw std::runtime_error("C# engine API version mismatch: rebuild the scripts");
    }
}

ScriptHost::~ScriptHost() {
    if (callbacks_.shutdown) callbacks_.shutdown();
}

void ScriptHost::update(const WtFrameInfo& frame) {
    const auto start = std::chrono::steady_clock::now();
    callbacks_.update(&frame);
    lastUpdateMicros_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
}
