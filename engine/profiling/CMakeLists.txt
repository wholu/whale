add_library(whale_profiling STATIC
    src/Bench.cpp
    src/Json.cpp
)

target_include_directories(whale_profiling PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_profiling PUBLIC
    whale_core
)

# Recording the commit makes a JSON result traceable without reading build logs. A missing git
# executable (source tarball, packaging sandbox) is not an error: the field becomes "unknown".
execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    OUTPUT_VARIABLE WHALE_GIT_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE WHALE_GIT_RESULT
)
if(NOT WHALE_GIT_RESULT EQUAL 0 OR WHALE_GIT_COMMIT STREQUAL "")
    set(WHALE_GIT_COMMIT "unknown")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "")
    set(WHALE_BENCH_BUILD_TYPE "none")
else()
    set(WHALE_BENCH_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
endif()

target_compile_definitions(whale_profiling PRIVATE
    WHALE_GIT_COMMIT="${WHALE_GIT_COMMIT}"
    WHALE_BENCH_BUILD_TYPE="${WHALE_BENCH_BUILD_TYPE}"
)

if(MSVC)
    target_compile_options(whale_profiling PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_profiling PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
