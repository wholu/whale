# Games developed inside the engine repository.
#
# `lantern-rift/CMakeLists.txt` is the standalone build used once this game is split into its own public
# repository: it vendors the engine and configures everything itself. Inside the engine repository the engine is
# already configured, so this file builds the same sources against the existing targets. Same sources, same
# flags - only who owns the engine build differs.

add_executable(lantern_rift
    lantern-rift/src/main.cpp
    lantern-rift/src/level.cpp
    lantern-rift/src/player.cpp
    lantern-rift/src/hud.cpp
    lantern-rift/src/scene_render.cpp
    lantern-rift/src/bloom.cpp
    lantern-rift/src/embers.cpp
    lantern-rift/src/flora.cpp
    lantern-rift/src/sun_shadows.cpp
    lantern-rift/src/leaf_atlas.cpp
)
target_include_directories(lantern_rift PRIVATE lantern-rift/src)
target_link_libraries(lantern_rift PRIVATE
    whale_core
    whale_gameplay
    whale_renderer
    whale_renderer_device
    whale_rhi
    whale_platform
    whale_input
    whale_golden_support
)

# shaders ship next to the executable, but in a directory of their own: a game shader that shares a name with an
# engine shader used to overwrite it in the flat `shaders/` directory, and the sample then silently ran the game's
# shader (that is exactly how `sky.frag` from this game broke the IBL sky pass). A game that forgot to copy them
# still runs: it logs and draws the clear colour, so a missing shader is visible, not fatal.
#
# The shaders are compiled here. This target used to copy pre-built `.spv` files out of
# `lantern-rift/shaders/`, which nothing in the build ever produced and which were not in git: a clean checkout
# linked the game and then failed the post-build step on fifteen missing files. Compiling into the build tree
# keeps the source directory free of generated binaries and makes a shader edit rebuild the game, exactly as
# `samples/CMakeLists.txt` does for the engine shaders.
find_program(WHALE_GAME_GLSLC
    NAMES glslangValidator
    HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin"
)
if(NOT WHALE_GAME_GLSLC)
    message(FATAL_ERROR "glslangValidator not found. Install the Vulkan SDK.")
endif()

set(WHALE_LANTERN_SHADER_DIR "${CMAKE_BINARY_DIR}/bin/shaders/lantern-rift")
set(WHALE_LANTERN_SHADERS
    scene.vert
    scene.frag
    sky.vert
    sky.frag
    post.vert
    bloom_prefilter.frag
    bloom_blur.frag
    post_composite.frag
    ember.vert
    ember.frag
    flora.vert
    flora.frag
    shadow.vert
    shadow.frag
    fxaa.frag
)

set(WHALE_LANTERN_SPIRV)
foreach(shader IN LISTS WHALE_LANTERN_SHADERS)
    set(shader_source "${CMAKE_CURRENT_SOURCE_DIR}/lantern-rift/shaders/${shader}")
    set(shader_output "${WHALE_LANTERN_SHADER_DIR}/${shader}.spv")
    add_custom_command(
        OUTPUT "${shader_output}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${WHALE_LANTERN_SHADER_DIR}"
        COMMAND "${WHALE_GAME_GLSLC}" -V --target-env vulkan1.2 "${shader_source}" -o "${shader_output}"
        DEPENDS "${shader_source}"
        COMMENT "Compiling lantern-rift ${shader}"
        VERBATIM
    )
    list(APPEND WHALE_LANTERN_SPIRV "${shader_output}")
endforeach()

add_custom_target(lantern_rift_shaders DEPENDS ${WHALE_LANTERN_SPIRV})
add_dependencies(lantern_rift lantern_rift_shaders)
