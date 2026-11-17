# Trellis: hierarchical, data-driven state machine runtime. Selects states,
# drives the enter/tick/exit lifecycle, and orders transitions. Behavior comes
# from consumer-supplied task/condition/evaluator nodes. Graphics- and
# ECS-independent: depends only on whale_core.
add_library(whale_trellis STATIC
    src/TrellisInstance.cpp
    src/TrellisTick.cpp
)

target_include_directories(whale_trellis PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_trellis PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_trellis
    PUBLIC whale_core
)

if(MSVC)
    target_compile_options(whale_trellis PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_trellis PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
