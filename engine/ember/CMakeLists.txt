add_library(whale_ember STATIC
    src/GpuParticle.cpp
    src/MeshSdf.cpp
)

target_include_directories(whale_ember PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_ember PUBLIC
    whale_core
    whale_particles
    whale_asset
)

if(MSVC)
    target_compile_options(whale_ember PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_ember PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
