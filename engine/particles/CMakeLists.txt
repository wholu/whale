add_library(whale_particles STATIC
    src/EmitterAsset.cpp
    src/ParticleBudget.cpp
    src/ParticleComponents.cpp
    src/ParticleCurve.cpp
    src/ParticleRender.cpp
    src/ParticleRng.cpp
    src/ParticleSceneSystem.cpp
    src/ParticleSystem.cpp
    src/ParticlePlaybackType.cpp
)

target_include_directories(whale_particles PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_particles PUBLIC
    whale_core
    whale_scene
)

if(MSVC)
    target_compile_options(whale_particles PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_particles PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
