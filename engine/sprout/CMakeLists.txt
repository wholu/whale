# Procedural content generation: point clouds, typed node graphs, deterministic
# seeds, worker-backed streaming cells, and the ECS instance bridge. Graphics-free
# so the headless tests and CLI exercise the same execution path as the game.
add_library(whale_sprout STATIC
    src/DynamicDensity.cpp
    src/EditorSession.cpp
    src/Graph.cpp
    src/Nodes.cpp
    src/PointCloud.cpp
    src/Runtime.cpp
    src/Serialization.cpp
)

target_include_directories(whale_sprout PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_sprout PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# The scene dependency is only for the runtime's ECS cell writer. Graph
# evaluation, serialization, and tests do not need the renderer or RHI.
target_link_libraries(whale_sprout PUBLIC whale_core whale_scene)

find_package(Threads REQUIRED)
target_link_libraries(whale_sprout PUBLIC Threads::Threads)

if(MSVC)
    target_compile_options(whale_sprout PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_sprout PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
