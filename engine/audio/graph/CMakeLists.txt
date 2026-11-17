add_library(whale_audio_graph STATIC
    src/GraphAsset.cpp
    src/GraphBuiltins.cpp
    src/GraphGameplay.cpp
    src/GraphInstance.cpp
    src/GraphNode.cpp
    src/GraphProgram.cpp
    src/GraphRuntime.cpp
    src/GraphWav.cpp
)

target_include_directories(whale_audio_graph PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_audio_graph PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# The graph module builds on the mixer's clip/DSP primitives but never touches
# the device. It is graphics-independent and safe to link into headless tools.
target_link_libraries(whale_audio_graph
    PUBLIC whale_audio
)

if(MSVC)
    target_compile_options(whale_audio_graph PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_audio_graph PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
