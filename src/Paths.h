#pragma once

#include <string>

// Where the game's data lives. A packaged build keeps shaders/, scripts/ and textures/ next to the
// executable; a development build finds them in the build and source trees instead (the compile-time
// SHADER_DIR / SCRIPT_DIR / TEXTURE_DIR). Each returns a directory path ending in '/'.
namespace paths {

std::string shaderDir();
std::string scriptDir();   // $WORLDTHING_SCRIPT_DIR overrides
std::string textureDir();

// <exe dir>/dotnet when a .NET runtime is bundled with the game (it holds host/fxr), else empty.
std::string bundledDotnetRoot();

}  // namespace paths
