# ECS: archetype chunk storage, command buffers, observers and processing
# phases for high-count simulation. Graphics- and world-free: depends only on
# core, so the headless CI lane exercises the same storage the systems run over.
add_library(whale_ecs STATIC
    src/Ecs.cpp
    src/CommandBuffer.cpp
    src/Observers.cpp
    src/Phases.cpp
    src/Query.cpp
    src/Scheduler.cpp
    src/ConcurrentStore.cpp
)

target_include_directories(whale_ecs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_ecs PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_ecs
    PUBLIC whale_core
)

if(MSVC)
    target_compile_options(whale_ecs PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_ecs PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
