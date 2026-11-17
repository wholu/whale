# Recast & Detour supply the navmesh builder, serialization, and path queries.
# They are zlib-licensed and independent of the graphics stack, so navigation
# builds with WHALE_BUILD_GRAPHICS=OFF. The demo, examples, and upstream tests
# are disabled; whale only links the Recast and Detour libraries.
include(FetchContent)

# Recast 1.6.0 declares cmake_minimum_required(VERSION 3.1), which CMake 4
# rejects. Raise the policy floor for third-party projects only; the whale
# top-level project still declares 3.28.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Minimum policy version for third-party projects" FORCE)
endif()

set(RECASTNAVIGATION_DEMO OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_TESTS OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_EXAMPLES OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_DT_POLYREF64 OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_DT_VIRTUAL_QUERYFILTER OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    RecastNavigation
    GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git
    GIT_TAG v1.6.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(RecastNavigation)

if(NOT TARGET Recast OR NOT TARGET Detour)
    message(FATAL_ERROR "Recast/Detour targets not found after FetchContent")
endif()
