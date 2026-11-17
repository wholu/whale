# Visage: facial rig, morph-target evaluation, expression presets, and the
# procedural blink/saccade/breath/lip-flap layers. Graphics-independent so the
# CPU contracts build in the headless lane; the renderer consumes the evaluated
# weights and the demo uploads the evaluated vertex stream.
add_library(whale_visage STATIC
    src/Face.cpp
    src/FaceFrame.cpp
    src/FaceLod.cpp
    src/Morph.cpp
)

target_include_directories(whale_visage PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_visage PUBLIC
    whale_core
    whale_animation
)

if(MSVC)
    target_compile_options(whale_visage PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_visage PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
