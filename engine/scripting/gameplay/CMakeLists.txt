# M17.3 gameplay bindings and hot reload.
#
# Build pipeline (all outputs live under the build tree):
#   whale_gameplay_dump        reflection registry -> gameplay-manifest.json
#   whale_bindgen              manifest -> GameplayBindings.g.h/.cpp + Math.g.cs/Components.g.cs
#   whale_script_abi_info      ScriptApi.h -> NativeAbi.g.cs
#   dotnet build             managed/Gameplay -> managed/Gameplay/Whale.Gameplay.dll
#
# GameplayBindings.g.cpp is compiled into whale_scripting_gameplay, so the generated
# layout asserts and accessor bodies are part of the native build on every lane.

if(NOT WHALE_BUILD_SCRIPTING)
    return()
endif()

find_program(WHALE_DOTNET_EXECUTABLE
    NAMES dotnet dotnet.exe
    HINTS
        "$ENV{DOTNET_ROOT}"
        "C:/Program Files/dotnet"
        "C:/Program Files (x86)/dotnet"
        "/usr/share/dotnet"
        "/usr/lib/dotnet"
        "/usr/local/share/dotnet"
    DOC "dotnet host used to build Whale.Gameplay and gameplay script fixtures"
)

if(NOT WHALE_DOTNET_EXECUTABLE)
    message(FATAL_ERROR
        "WHALE_BUILD_SCRIPTING=ON but no dotnet executable was found. "
        "Install the .NET SDK, set DOTNET_ROOT, or configure with "
        "-DWHALE_BUILD_SCRIPTING=OFF.")
endif()

set(WHALE_GAMEPLAY_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated/gameplay")
set(WHALE_GAMEPLAY_GENERATED_CSHARP "${WHALE_GAMEPLAY_GENERATED_DIR}/csharp")
set(WHALE_GAMEPLAY_MANIFEST "${WHALE_GAMEPLAY_GENERATED_DIR}/gameplay-manifest.json")
set(WHALE_GAMEPLAY_HEADER "${WHALE_GAMEPLAY_GENERATED_DIR}/GameplayBindings.g.h")
set(WHALE_GAMEPLAY_SOURCE "${WHALE_GAMEPLAY_GENERATED_DIR}/GameplayBindings.g.cpp")
set(WHALE_GAMEPLAY_CS_MATH "${WHALE_GAMEPLAY_GENERATED_CSHARP}/Math.g.cs")
set(WHALE_GAMEPLAY_CS_COMPONENTS "${WHALE_GAMEPLAY_GENERATED_CSHARP}/Components.g.cs")
set(WHALE_GAMEPLAY_CS_ABI "${WHALE_GAMEPLAY_GENERATED_CSHARP}/NativeAbi.g.cs")

set(WHALE_GAMEPLAY_MANAGED_PROJECT_DIR "${PROJECT_SOURCE_DIR}/managed/Gameplay")
set(WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR "${CMAKE_BINARY_DIR}/managed/Gameplay")
set(WHALE_GAMEPLAY_MANAGED_OBJ_DIR "${CMAKE_BINARY_DIR}/scripting/gameplay-managed-obj")
set(WHALE_GAMEPLAY_MANAGED_DLL "${WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR}/Whale.Gameplay.dll")
set(WHALE_GAMEPLAY_MANAGED_RUNTIMECONFIG
    "${WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR}/Whale.Gameplay.runtimeconfig.json")
set(WHALE_GAMEPLAY_MANAGED_DEPS "${WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR}/Whale.Gameplay.deps.json")

# -- Native dump tool -------------------------------------------------------
add_executable(whale_gameplay_dump
    dump/GameplayDump.cpp
    src/GameplayTypes.cpp
)
target_link_libraries(whale_gameplay_dump PRIVATE whale_bindgen_core whale_scene whale_reflection whale_input)
target_include_directories(whale_gameplay_dump PRIVATE
    "${PROJECT_SOURCE_DIR}/engine/scripting/include"
)
target_compile_features(whale_gameplay_dump PRIVATE cxx_std_${WHALE_CXX_STANDARD})

# -- Managed mirror of the scripting ABI constants --------------------------
add_executable(whale_script_abi_info tools/ScriptAbiInfo.cpp)
target_link_libraries(whale_script_abi_info PRIVATE whale_scripting)
target_compile_features(whale_script_abi_info PRIVATE cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_gameplay_dump PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    target_compile_options(whale_script_abi_info PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_gameplay_dump PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(whale_script_abi_info PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# -- Manifest + generated C ABI / C# mirrors --------------------------------
add_custom_command(
    OUTPUT "${WHALE_GAMEPLAY_MANIFEST}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_GAMEPLAY_GENERATED_DIR}"
    COMMAND "$<TARGET_FILE:whale_gameplay_dump>" --output "${WHALE_GAMEPLAY_MANIFEST}"
    DEPENDS whale_gameplay_dump
    COMMENT "Dumping gameplay reflection manifest"
    VERBATIM
)

add_custom_command(
    OUTPUT
        "${WHALE_GAMEPLAY_HEADER}"
        "${WHALE_GAMEPLAY_SOURCE}"
        "${WHALE_GAMEPLAY_CS_MATH}"
        "${WHALE_GAMEPLAY_CS_COMPONENTS}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${WHALE_GAMEPLAY_GENERATED_DIR}"
        "${WHALE_GAMEPLAY_GENERATED_CSHARP}"
    COMMAND "$<TARGET_FILE:whale_bindgen>"
        --manifest "${WHALE_GAMEPLAY_MANIFEST}"
        --header "${WHALE_GAMEPLAY_HEADER}"
        --source "${WHALE_GAMEPLAY_SOURCE}"
        --csharp "${WHALE_GAMEPLAY_GENERATED_CSHARP}"
        --include "whale/scripting/gameplay/GameplayBindings.h"
        --namespace "Whale.Scripting.Generated"
        --descriptor-prefix "whale_gameplay_"
    DEPENDS
        "${WHALE_GAMEPLAY_MANIFEST}"
        whale_bindgen
    COMMENT "Generating gameplay C ABI and C# mirrors"
    VERBATIM
)

add_custom_command(
    OUTPUT "${WHALE_GAMEPLAY_CS_ABI}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${WHALE_GAMEPLAY_GENERATED_CSHARP}"
    COMMAND "$<TARGET_FILE:whale_script_abi_info>" --csharp "${WHALE_GAMEPLAY_CS_ABI}"
    DEPENDS whale_script_abi_info
    COMMENT "Generating managed scripting ABI constants"
    VERBATIM
)

# -- Native gameplay runtime ------------------------------------------------
set_source_files_properties(
    "${WHALE_GAMEPLAY_HEADER}"
    "${WHALE_GAMEPLAY_SOURCE}"
    PROPERTIES GENERATED TRUE
)

add_library(whale_scripting_gameplay STATIC
    src/GameplayRuntime.cpp
    src/GameplayTypes.cpp
    "${WHALE_GAMEPLAY_SOURCE}"
    "${WHALE_GAMEPLAY_HEADER}"
)

target_include_directories(whale_scripting_gameplay PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    "${WHALE_GAMEPLAY_GENERATED_DIR}"
)

target_compile_features(whale_scripting_gameplay PUBLIC cxx_std_${WHALE_CXX_STANDARD})
target_link_libraries(whale_scripting_gameplay PUBLIC
    whale_scripting
    whale_scene
    whale_asset
    whale_reflection
    whale_input
)

if(MSVC)
    target_compile_options(whale_scripting_gameplay PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_scripting_gameplay PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# -- Managed bootstrap assembly ---------------------------------------------
file(GLOB WHALE_GAMEPLAY_MANAGED_SOURCES CONFIGURE_DEPENDS
    "${WHALE_GAMEPLAY_MANAGED_PROJECT_DIR}/*.cs")

add_custom_command(
    OUTPUT
        "${WHALE_GAMEPLAY_MANAGED_DLL}"
        "${WHALE_GAMEPLAY_MANAGED_RUNTIMECONFIG}"
        "${WHALE_GAMEPLAY_MANAGED_DEPS}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR}"
        "${WHALE_GAMEPLAY_MANAGED_OBJ_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E env
        "DOTNET_CLI_TELEMETRY_OPTOUT=1"
        "DOTNET_NOLOGO=1"
        "DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1"
        "${WHALE_DOTNET_EXECUTABLE}" build
        "${WHALE_GAMEPLAY_MANAGED_PROJECT_DIR}/Whale.Gameplay.csproj"
        -c Release
        --nologo
        -o "${WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR}"
        "-p:BaseIntermediateOutputPath=${WHALE_GAMEPLAY_MANAGED_OBJ_DIR}/"
        "-p:WhaleGeneratedDir=${WHALE_GAMEPLAY_GENERATED_CSHARP}"
    DEPENDS
        "${WHALE_GAMEPLAY_MANAGED_PROJECT_DIR}/Whale.Gameplay.csproj"
        ${WHALE_GAMEPLAY_MANAGED_SOURCES}
        "${WHALE_GAMEPLAY_CS_MATH}"
        "${WHALE_GAMEPLAY_CS_COMPONENTS}"
        "${WHALE_GAMEPLAY_CS_ABI}"
    COMMENT "Building managed gameplay bootstrap (Whale.Gameplay)"
    VERBATIM
)

add_custom_target(whale_gameplay_managed ALL
    DEPENDS
        "${WHALE_GAMEPLAY_MANAGED_DLL}"
        "${WHALE_GAMEPLAY_MANAGED_RUNTIMECONFIG}"
        "${WHALE_GAMEPLAY_MANAGED_DEPS}"
)

# Public variables for samples and tests that need the built managed layout.
set(WHALE_GAMEPLAY_MANAGED_DIR "${WHALE_GAMEPLAY_MANAGED_OUTPUT_DIR}" PARENT_SCOPE)
set(WHALE_GAMEPLAY_MANAGED_DLL "${WHALE_GAMEPLAY_MANAGED_DLL}" PARENT_SCOPE)
set(WHALE_GAMEPLAY_MANAGED_RUNTIMECONFIG "${WHALE_GAMEPLAY_MANAGED_RUNTIMECONFIG}" PARENT_SCOPE)
set(WHALE_GAMEPLAY_GENERATED_DIR "${WHALE_GAMEPLAY_GENERATED_DIR}" PARENT_SCOPE)
set(WHALE_DOTNET_EXECUTABLE "${WHALE_DOTNET_EXECUTABLE}" PARENT_SCOPE)
