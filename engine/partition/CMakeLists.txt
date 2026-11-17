# Partition: the spatial hash over a persistent level - cell identity, the
# streaming schedule and the broad-phase query. Graphics-, scene- and
# ECS-independent: depends only on whale_core, so the headless lane and any
# future scene/editor bridge can use it without a GPU.
add_library(whale_partition STATIC
    src/Partition.cpp
    src/StreamingSources.cpp
    src/EntityRegistry.cpp
)

target_include_directories(whale_partition PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_partition PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_partition
    PUBLIC whale_core
)

if(MSVC)
    target_compile_options(whale_partition PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_partition PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
