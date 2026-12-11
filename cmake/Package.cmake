# Assembles a self-contained, relocatable game folder. Run through the 'package' target:
#     cmake --build build-release --target package
# Inputs (-D): EXE, SHADER_DIR, SCRIPT_DIR, TEXTURE_DIR, DOTNET_ROOT, OUT_DIR, STRIP
# The packaged executable finds shaders/, scripts/, textures/ and dotnet/ next to itself (src/Paths.cpp).

file(REMOVE_RECURSE ${OUT_DIR})
file(MAKE_DIRECTORY ${OUT_DIR})

# Executable, without debug info.
file(COPY ${EXE} DESTINATION ${OUT_DIR})
get_filename_component(_exe_name ${EXE} NAME)
get_filename_component(_exe_dir ${EXE} DIRECTORY)
if(EXISTS ${_exe_dir}/nethost.dll)  # Windows: nethost is a DLL next to the executable
    file(COPY ${_exe_dir}/nethost.dll DESTINATION ${OUT_DIR})
endif()
if(STRIP)
    execute_process(COMMAND ${STRIP} --strip-unneeded ${OUT_DIR}/${_exe_name} COMMAND_ERROR_IS_FATAL ANY)
endif()

# Compiled shaders.
file(GLOB _spv ${SHADER_DIR}/*.spv)
file(COPY ${_spv} DESTINATION ${OUT_DIR}/shaders)

# C# assemblies (the runtime needs the .dll, .deps.json and .runtimeconfig.json files).
file(GLOB _scripts ${SCRIPT_DIR}/*.dll ${SCRIPT_DIR}/*.json)
file(COPY ${_scripts} DESTINATION ${OUT_DIR}/scripts)

# Textures the game loads at runtime.
file(COPY ${TEXTURE_DIR}/blocks64 ${TEXTURE_DIR}/player DESTINATION ${OUT_DIR}/textures
     FILES_MATCHING PATTERN "*.png")

# A private copy of the .NET runtime, so players do not have to install .NET: host/fxr plus the
# newest Microsoft.NETCore.App 10.x.
file(GLOB _fxr LIST_DIRECTORIES true ${DOTNET_ROOT}/host/fxr/10.*)
file(GLOB _netcore LIST_DIRECTORIES true ${DOTNET_ROOT}/shared/Microsoft.NETCore.App/10.*)
if(NOT _fxr OR NOT _netcore)
    message(FATAL_ERROR "No .NET 10 runtime under ${DOTNET_ROOT} to bundle")
endif()
list(SORT _fxr COMPARE NATURAL ORDER DESCENDING)
list(SORT _netcore COMPARE NATURAL ORDER DESCENDING)
list(GET _fxr 0 _fxr)
list(GET _netcore 0 _netcore)
file(COPY ${_fxr} DESTINATION ${OUT_DIR}/dotnet/host/fxr)
file(COPY ${_netcore} DESTINATION ${OUT_DIR}/dotnet/shared/Microsoft.NETCore.App)
foreach(_f LICENSE.txt ThirdPartyNotices.txt)
    if(EXISTS ${DOTNET_ROOT}/${_f})
        file(COPY ${DOTNET_ROOT}/${_f} DESTINATION ${OUT_DIR}/dotnet)
    endif()
endforeach()

get_filename_component(_rt ${_netcore} NAME)
message(STATUS "Packaged ${OUT_DIR} (.NET runtime ${_rt})")
