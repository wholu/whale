add_library(whale_audio STATIC
    src/AudioBusGraph.cpp
    src/AudioClip.cpp
    src/AudioConvolution.cpp
    src/AudioConvolutionBlend.cpp
    src/AudioConvolutionStereo.cpp
    src/AudioIrStream.cpp
    src/AudioDevice.cpp
    src/AudioDsp.cpp
    src/AudioHrtf.cpp
    src/AudioHrtfIr.cpp
    src/AudioHrirDataset.cpp
    src/AudioHrirBake.cpp
    src/AudioHrirManifest.cpp
    src/AudioMixer.cpp
    src/LoudnessMonitor.cpp
    src/AudioSpatial.cpp
    src/AudioSynth.cpp
    src/AudioSystem.cpp
    src/Cadence.cpp
    src/CadencePlayer.cpp
    src/SoundClass.cpp
    src/StreamSource.cpp
)

target_include_directories(whale_audio PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_audio PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Audio is graphics-independent: it depends on the ECS for components and on
# miniaudio for the device/decoders only. The mixer never calls ma_engine.
target_link_libraries(whale_audio
    PUBLIC whale_core whale_scene
    PRIVATE whale_miniaudio
)

if(MSVC)
    target_compile_options(whale_audio PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_audio PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Cadence graph runtime (A1). Kept a separate static library so headless tools
# and the tests can link the graph without the device.
add_subdirectory(graph)
