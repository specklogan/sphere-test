cmake_minimum_required(VERSION 3.24)
project(WorldThing LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# --- Dependencies -----------------------------------------------------------
find_package(Vulkan REQUIRED COMPONENTS glslc)
find_package(glm CONFIG QUIET)
find_path(GLM_INCLUDE_DIR glm/glm.hpp HINTS ${Vulkan_INCLUDE_DIRS} $ENV{VULKAN_SDK}/include)
find_package(Threads REQUIRED)

find_path(VMA_INCLUDE_DIR vma/vk_mem_alloc.h
    HINTS ${Vulkan_INCLUDE_DIRS} $ENV{VULKAN_SDK}/include)
if(NOT VMA_INCLUDE_DIR)
    # The Vulkan SDK only ships VMA as an optional component (e.g. not in a default Windows install).
    set(_vma_header ${CMAKE_BINARY_DIR}/_deps/vma/include/vma/vk_mem_alloc.h)
    if(NOT EXISTS ${_vma_header})
        message(STATUS "vk_mem_alloc.h not in the Vulkan SDK: downloading VMA 3.3.0")
        file(DOWNLOAD
            https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/v3.3.0/include/vk_mem_alloc.h
            ${_vma_header} STATUS _vma_status TLS_VERIFY ON)
        list(GET _vma_status 0 _vma_code)
        if(NOT _vma_code EQUAL 0)
            file(REMOVE ${_vma_header})
            message(FATAL_ERROR "vk_mem_alloc.h not found and download failed: ${_vma_status}")
        endif()
    endif()
    set(VMA_INCLUDE_DIR ${CMAKE_BINARY_DIR}/_deps/vma/include CACHE PATH "" FORCE)
endif()

# .NET hosting (nethost) for the C# gameplay layer.
find_program(DOTNET_EXECUTABLE dotnet REQUIRED)
if(WIN32)
    # Import library for nethost.dll (the static libnethost.lib is built with /MT and clashes with /MD).
    set(NETHOST_LIB_NAME nethost.lib)
    set(NETHOST_RID win-x64)
else()
    set(NETHOST_LIB_NAME libnethost.a)
    set(NETHOST_RID *)
endif()
set(NETHOST_DIR "" CACHE PATH "Directory containing nethost.h, hostfxr.h and ${NETHOST_LIB_NAME}")
if(NOT NETHOST_DIR)
    get_filename_component(_dotnet_real ${DOTNET_EXECUTABLE} REALPATH)
    get_filename_component(_dotnet_root ${_dotnet_real} DIRECTORY)
    file(GLOB _nethost_candidates
        ${_dotnet_root}/packs/Microsoft.NETCore.App.Host.*/10.*/runtimes/${NETHOST_RID}/native/nethost.h)
    if(_nethost_candidates)
        list(SORT _nethost_candidates COMPARE NATURAL ORDER DESCENDING)
        list(GET _nethost_candidates 0 _nethost_header)
        get_filename_component(_nethost_dir ${_nethost_header} DIRECTORY)
        set(NETHOST_DIR ${_nethost_dir} CACHE PATH "" FORCE)
    endif()
endif()
if(NOT EXISTS ${NETHOST_DIR}/nethost.h OR NOT EXISTS ${NETHOST_DIR}/${NETHOST_LIB_NAME})
    message(FATAL_ERROR "nethost not found: install the .NET 10 SDK or set NETHOST_DIR")
endif()
message(STATUS "nethost: ${NETHOST_DIR}")

include(FetchContent)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_WAYLAND  OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(glfw)

# GLM is header-only; fetch it when neither a package nor the Vulkan SDK provides it.
if(NOT TARGET glm::glm AND NOT GLM_INCLUDE_DIR)
    FetchContent_Declare(glm
        GIT_REPOSITORY https://github.com/g-truc/glm.git
        GIT_TAG        1.0.1
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(glm)
endif()

# --- Shaders ----------------------------------------------------------------
set(SHADER_SRC_DIR ${CMAKE_SOURCE_DIR}/shaders)
set(SHADER_OUT_DIR ${CMAKE_BINARY_DIR}/shaders)
file(GLOB SHADER_SOURCES CONFIGURE_DEPENDS ${SHADER_SRC_DIR}/*.vert ${SHADER_SRC_DIR}/*.frag ${SHADER_SRC_DIR}/*.comp)
# Shared includes (#include "common.glsl"): not compiled on their own, but every shader rebuilds when they change.
file(GLOB SHADER_INCLUDES CONFIGURE_DEPENDS ${SHADER_SRC_DIR}/*.glsl)

set(SPIRV_OUTPUTS)
foreach(SHADER ${SHADER_SOURCES})
    get_filename_component(NAME ${SHADER} NAME)
    set(SPV ${SHADER_OUT_DIR}/${NAME}.spv)
    add_custom_command(
        OUTPUT ${SPV}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_OUT_DIR}
        COMMAND ${Vulkan_GLSLC_EXECUTABLE} --target-env=vulkan1.3 -O ${SHADER} -o ${SPV}
        DEPENDS ${SHADER} ${SHADER_INCLUDES}
        COMMENT "Compiling shader ${NAME}")
    list(APPEND SPIRV_OUTPUTS ${SPV})
endforeach()
add_custom_target(shaders DEPENDS ${SPIRV_OUTPUTS})

# --- C# scripts -------------------------------------------------------------
# Builds WorldThing.Engine (hosted runtime + API) and Game (gameplay) into build/scripts.
# While the game runs, rebuilding Game alone hot-reloads it:
#     dotnet build scripting/Game -o build/scripts
set(SCRIPT_SRC_DIR ${CMAKE_SOURCE_DIR}/scripting)
set(SCRIPT_OUT_DIR ${CMAKE_BINARY_DIR}/scripts)
file(GLOB_RECURSE SCRIPT_SOURCES CONFIGURE_DEPENDS
    ${SCRIPT_SRC_DIR}/*.cs ${SCRIPT_SRC_DIR}/*.csproj ${SCRIPT_SRC_DIR}/*.props ${SCRIPT_SRC_DIR}/*.json)
list(FILTER SCRIPT_SOURCES EXCLUDE REGEX "/(bin|obj)/")
set(SCRIPT_CONFIG $<IF:$<CONFIG:Debug>,Debug,Release>)
set(SCRIPT_STAMP ${CMAKE_BINARY_DIR}/scripts.stamp)
add_custom_command(
    OUTPUT ${SCRIPT_STAMP}
    COMMAND ${DOTNET_EXECUTABLE} build ${SCRIPT_SRC_DIR}/WorldThing.Engine/WorldThing.Engine.csproj
            -c ${SCRIPT_CONFIG} -o ${SCRIPT_OUT_DIR} --nologo -v quiet
    COMMAND ${DOTNET_EXECUTABLE} build ${SCRIPT_SRC_DIR}/Game/Game.csproj
            -c ${SCRIPT_CONFIG} -o ${SCRIPT_OUT_DIR} --nologo -v quiet
    COMMAND ${CMAKE_COMMAND} -E touch ${SCRIPT_STAMP}
    DEPENDS ${SCRIPT_SOURCES}
    COMMENT "Building C# scripts"
    VERBATIM)
add_custom_target(scripts DEPENDS ${SCRIPT_STAMP})

# --- Executable -------------------------------------------------------------
add_executable(WorldThing
    src/main.cpp
    src/App.cpp
    src/Settings.cpp
    src/VulkanContext.cpp
    src/Swapchain.cpp
    src/Renderer.cpp
    src/Shadows.cpp
    src/SkyBodies.cpp
    src/Mesh.cpp
    src/Planet.cpp
    src/Caves.cpp
    src/Terrain.cpp
    src/WorldMap.cpp
    src/WorldMapTool.cpp
    src/World.cpp
    src/WorldSave.cpp
    src/Rivers.cpp
    src/ChunkMesher.cpp
    src/BlockTextures.cpp
    src/Hud.cpp
    src/Gui.cpp
    src/JobSystem.cpp
    src/PlanetLod.cpp
    src/Player.cpp
    src/PlayerModel.cpp
    src/Physics.cpp
    src/Water.cpp
    src/Weather.cpp
    src/WeatherSystems.cpp
    src/Lightning.cpp
    src/Paths.cpp
    src/ScriptApi.cpp
    src/ScriptHost.cpp
    src/StbImage.cpp
    src/Vma.cpp)
add_dependencies(WorldThing shaders scripts)

target_include_directories(WorldThing SYSTEM PRIVATE ${VMA_INCLUDE_DIR} ${NETHOST_DIR}
    ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(WorldThing PRIVATE Vulkan::Vulkan glfw Threads::Threads
    ${NETHOST_DIR}/${NETHOST_LIB_NAME} ${CMAKE_DL_LIBS})
if(TARGET glm::glm)
    target_link_libraries(WorldThing PRIVATE glm::glm)
elseif(GLM_INCLUDE_DIR)
    target_include_directories(WorldThing SYSTEM PRIVATE ${GLM_INCLUDE_DIR})
endif()

target_compile_definitions(WorldThing PRIVATE
    SHADER_DIR="${SHADER_OUT_DIR}/"
    SCRIPT_DIR="${SCRIPT_OUT_DIR}/"
    TEXTURE_DIR="${CMAKE_SOURCE_DIR}/textures/"
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_RADIANS)
if(MSVC)
    target_compile_definitions(WorldThing PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS
        _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
    target_compile_options(WorldThing PRIVATE /W3 /utf-8 /Zc:__cplusplus /permissive-)
    add_custom_command(TARGET WorldThing POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NETHOST_DIR}/nethost.dll $<TARGET_FILE_DIR:WorldThing>)
else()
    target_compile_options(WorldThing PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Profile and play with an optimized build: cmake -B build-rel -DCMAKE_BUILD_TYPE=RelWithDebInfo
# (Debug keeps -O0 and the Vulkan validation layers, so it is several times slower.)
# -march=native: faster noise and meshing, but the binary only runs on CPUs like this one.
option(WORLDTHING_NATIVE "Optimize for this machine's CPU (-march=native)" OFF)
if(WORLDTHING_NATIVE AND NOT MSVC)
    target_compile_options(WorldThing PRIVATE -march=native)
endif()

# --- Package ----------------------------------------------------------------
# A folder to hand to players: the executable plus shaders, scripts, textures and a bundled .NET runtime.
#     cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
#     cmake --build build-release --target package      -> build-release/dist/
get_filename_component(_dotnet_real ${DOTNET_EXECUTABLE} REALPATH)
get_filename_component(DOTNET_ROOT_DIR ${_dotnet_real} DIRECTORY)
set(PACKAGE_DIR ${CMAKE_BINARY_DIR}/dist/WorldThing)
add_custom_target(package
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/dist
    COMMAND ${CMAKE_COMMAND}
        -DEXE=$<TARGET_FILE:WorldThing>
        -DSHADER_DIR=${SHADER_OUT_DIR}
        -DSCRIPT_DIR=${SCRIPT_OUT_DIR}
        -DTEXTURE_DIR=${CMAKE_SOURCE_DIR}/textures
        -DDOTNET_ROOT=${DOTNET_ROOT_DIR}
        -DOUT_DIR=${PACKAGE_DIR}
        -DSTRIP=${CMAKE_STRIP}
        -P ${CMAKE_SOURCE_DIR}/cmake/Package.cmake
    COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_BINARY_DIR}/dist
        ${CMAKE_COMMAND} -E tar czf WorldThing-linux-x64.tar.gz WorldThing
    DEPENDS WorldThing
    COMMENT "Packaging WorldThing into ${PACKAGE_DIR}"
    VERBATIM)
