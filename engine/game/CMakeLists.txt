add_library(whale_game_core STATIC
    src/AsyncSaveWriter.cpp
    src/CookedContent.cpp
    src/CutscenePlayer.cpp
    src/GameOptions.cpp
    src/GameScripts.cpp
    src/GameWorld.cpp
    src/HeadlessRunner.cpp
    src/InputMapping.cpp
    src/Interpolation.cpp
    src/LocaleDefaults.cpp
    src/Localization.cpp
    src/LocalServices.cpp
    src/ServicesSetup.cpp
    src/Json.cpp
    src/MosaicDraw.cpp
    src/MosaicTraversal.cpp
    src/ReplayTape.cpp
    src/RotatingLog.cpp
    src/SaveGame.cpp
    src/SaveIo.cpp
    src/SaveManager.cpp
    src/ScreenshotCapture.cpp
    src/SavePaths.cpp
    src/SceneSource.cpp
    src/Settings.cpp
    src/SpringArm.cpp
    src/ability/AbilityAttributes.cpp
    src/ability/AbilitySystem.cpp
    src/ability/AbilityTags.cpp
    src/VehicleCamera.cpp
    src/WorldStateHash.cpp
)

target_include_directories(whale_game_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_game_core PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# The simulation layer is graphics-independent: the same GameWorld powers the
# windowed sample, headless runs, and unit tests. Audio and navigation are
# CPU-side libraries; no SDL, Vulkan, or ImGui leaks in here.
target_link_libraries(whale_game_core PUBLIC
    whale_core
    whale_animation
    whale_asset
    whale_audio
    whale_input
    whale_navigation
    whale_physics
    whale_scene
    whale_mosaic
    # Achievements/stats/analytics seam; LocalServices is the desktop backend.
    whale_platform_services
    $<$<TARGET_EXISTS:whale_renderer>:whale_renderer>
    $<$<TARGET_EXISTS:whale_renderer_device>:whale_renderer_device>
)

# V2/A11: C# gameplay is optional. When scripting is enabled the game links the
# M17.3 runtime and GameScripts binds the player/patrol entities; without it the
# same translation unit compiles to the disabled stubs, so the headless CI lane
# and a --no-scripts launch still work.
if(WHALE_BUILD_SCRIPTING)
    target_link_libraries(whale_game_core PUBLIC whale_scripting_gameplay)
    target_compile_definitions(whale_game_core PUBLIC WHALE_GAME_HAS_SCRIPTING=1)
endif()

if(MSVC)
    target_compile_options(whale_game_core PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_game_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# whale_game_core itself builds headless, and its MosaicDraw.cpp can only call
# HlodGpuMerge when that target exists (it needs a live RHI object). The macro below
# mirrors that: graphics OFF leaves MosaicDraw on its documented no-GPU stub path.
if(WHALE_BUILD_GRAPHICS)
    target_compile_definitions(whale_game_core PUBLIC WHALE_GAME_GPU_MERGE=1)
endif()

if(WHALE_BUILD_GRAPHICS)
    add_library(whale_game_app STATIC
        src/GameApp.cpp
        src/GameRenderer.cpp
    # GameRenderer split (module-layout split lane): the struct lives in GameRendererImpl.h
    src/GameRendererResources.cpp
    src/GameRendererMosaic.cpp
    src/GameRendererCooked.cpp
    src/GameRendererGraph.cpp
    src/GameRendererDraw.cpp
    )

    target_include_directories(whale_game_app PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_compile_features(whale_game_app PUBLIC cxx_std_${WHALE_CXX_STANDARD})

    target_link_libraries(whale_game_app PUBLIC
        whale_game_core
        whale_asset
        whale_platform
        whale_profiling
        whale_rhi_backend
        whale_renderer
        whale_renderer_device
        whale_ui
        whale_golden_support
    )

    if(MSVC)
        target_compile_options(whale_game_app PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    else()
        target_compile_options(whale_game_app PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()
