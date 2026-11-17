add_library(whale_cinematic STATIC
    src/CinematicTimeline.cpp
    src/VideoExporter.cpp
)

target_include_directories(whale_cinematic PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_cinematic PUBLIC
    whale_core
    whale_scene
    whale_editor_core
)

target_compile_features(whale_cinematic PUBLIC cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_cinematic PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_cinematic PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
