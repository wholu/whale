add_library(whale_scene STATIC
    src/ComponentRegistry.cpp
    src/Hierarchy.cpp
    src/Hlod.cpp
    src/Scene.cpp
    src/SceneSerialization.cpp
    src/PvsSolver.cpp
    src/Serialization.cpp
    src/SimulationLoop.cpp
    src/Systems.cpp
    src/SystemScheduler.cpp
    src/TransformSystem.cpp
    src/systems/AnimationSystem.cpp
    src/systems/BehaviorTreeSystem.cpp
    src/systems/DestructionSyncSystem.cpp
    src/systems/NavigationSystem.cpp
    src/systems/PhysicsSyncSystem.cpp
)

target_include_directories(whale_scene PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_scene PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Scene is deliberately independent of the graphics stack: it links core,
# animation, navigation, ai, and physics. The dependency direction is
# scene -> ai -> navigation -> core, so Recast/Detour never leak into ECS
# headers and the behavior tree runtime never sees scene types.
target_link_libraries(whale_scene PUBLIC whale_core whale_animation whale_navigation whale_ai whale_physics)

if(MSVC)
    target_compile_options(whale_scene PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_scene PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
