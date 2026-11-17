add_library(whale_ragdoll STATIC
    src/Ragdoll.cpp
    src/RagdollProfile.cpp
)

target_include_directories(whale_ragdoll PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_ragdoll PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Ragdolls couple animation skeletons to the Jolt wrapper. Like animation and
# physics, this module is graphics-independent so the headless CI lane covers
# the simulation and determinism tests.
target_link_libraries(whale_ragdoll PUBLIC whale_core whale_animation whale_physics)

if(MSVC)
    target_compile_options(whale_ragdoll PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_ragdoll PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
