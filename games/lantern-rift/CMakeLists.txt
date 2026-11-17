# Lantern Rift: a standalone showcase game built on the vendored Whale engine.
#
# The engine is expected at `engine/` in this repository (see README). Everything the game needs from the
# engine is a public target; the game adds no engine code, which is what lets the repository stand on its own.

cmake_minimum_required(VERSION 3.24)
project(lantern_rift CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(WHALE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/engine" CACHE PATH "Whale engine checkout")
if (NOT EXISTS "${WHALE_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "Whale engine not found at ${WHALE_ROOT}. Vendor it under engine/ or set WHALE_ROOT.")
endif()
add_subdirectory("${WHALE_ROOT}" whale)

add_executable(lantern_rift
    src/main.cpp
    src/level.cpp
    src/hud.cpp
)
target_include_directories(lantern_rift PRIVATE src)
target_link_libraries(lantern_rift PRIVATE
    whale_core
    whale_gameplay
    whale_renderer
    whale_renderer_device
    whale_rhi
    whale_platform
)
