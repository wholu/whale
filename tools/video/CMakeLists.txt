# whale_video needs the PNG encoder (whale_golden_support), which is only part
# of graphics builds. Headless configurations skip the executable.
if(WHALE_BUILD_GRAPHICS)
    add_executable(whale_video src/Main.cpp)

    target_link_libraries(whale_video PRIVATE
        whale_cinematic
        whale_editor_core
        whale_scene
        whale_asset
        whale_golden_support
        whale_automation
        whale_core
    )

    target_compile_features(whale_video PRIVATE cxx_std_${WHALE_CXX_STANDARD})

    if(MSVC)
        target_compile_options(whale_video PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    else()
        target_compile_options(whale_video PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()
