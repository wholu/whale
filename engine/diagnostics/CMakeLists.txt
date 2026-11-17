add_library(whale_diagnostics STATIC
    src/CrashHandler.cpp
    src/Telemetry.cpp
    src/ProcessMemory.cpp
)

target_include_directories(whale_diagnostics PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_diagnostics PUBLIC
    whale_core
)

target_compile_features(whale_diagnostics PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Build identity is embedded in crash reports. A source archive without .git
# falls back to "unknown" rather than failing the build.
set(WHALE_GIT_COMMIT "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE WHALE_GIT_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE WHALE_GIT_RESULT
    )
    if(NOT WHALE_GIT_RESULT EQUAL 0 OR WHALE_GIT_COMMIT STREQUAL "")
        set(WHALE_GIT_COMMIT "unknown")
    endif()
endif()

target_compile_definitions(whale_diagnostics PUBLIC
    WHALE_BUILD_VERSION="${PROJECT_VERSION}"
    WHALE_BUILD_COMMIT="${WHALE_GIT_COMMIT}"
    WHALE_BUILD_ID="${PROJECT_VERSION}+${WHALE_GIT_COMMIT}"
)

if(MSVC)
    target_compile_options(whale_diagnostics PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_diagnostics PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(WIN32)
    target_link_libraries(whale_diagnostics PRIVATE dbghelp psapi version)
elseif(UNIX)
    target_link_libraries(whale_diagnostics PRIVATE ${CMAKE_DL_LIBS})
endif()
