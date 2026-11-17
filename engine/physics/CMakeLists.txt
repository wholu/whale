add_library(whale_physics STATIC
    src/Character.cpp
    src/DebugRenderer.cpp
    src/DestructionSystem.cpp
    src/FractureAsset.cpp
    src/FractureGenerator.cpp
    src/Joints.cpp
    src/Layers.cpp
    src/PhysicsWorld.cpp
    src/Queries.cpp
    src/ShapeFactory.cpp
    src/Vehicle.cpp
)

target_include_directories(whale_physics PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_physics PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Jolt is part of the public interface because DebugRenderer.h exposes the
# JPH_DEBUG_RENDERER switch, and the compile definitions must stay consistent.
target_link_libraries(whale_physics PUBLIC whale_core Jolt::Jolt)

if(MSVC)
    target_compile_options(whale_physics PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_physics PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
