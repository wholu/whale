add_library(whale_navigation STATIC
    src/Crowd.cpp
    src/CrowdSteering.cpp
    src/NavAgent.cpp
    src/NavMesh.cpp
)

target_include_directories(whale_navigation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_navigation PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Recast/Detour are implementation details: only this target includes their
# headers. Consumers see navmesh types and opaque query results.
target_link_libraries(whale_navigation
    PUBLIC whale_core
    PRIVATE Recast Detour DetourCrowd
)

if(MSVC)
    target_compile_options(whale_navigation PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_navigation PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
