# Console, save, and network seams have no graphics dependency. They live in
# their own target so the headless CI lane compiles and tests the public console
# interface while the SDL window target stays behind WHALE_BUILD_GRAPHICS.
add_library(whale_platform_services STATIC
    src/Achievements.cpp
    src/Console.cpp
    src/Network.cpp
    src/SaveData.cpp
)

target_include_directories(whale_platform_services PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_platform_services PUBLIC
    whale_core
)

target_compile_features(whale_platform_services PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# The NDA adapter is never part of this repository. Point the cache entry at a
# directory outside the source tree; that directory must define the
# `whale_console_adapter` OBJECT library and export
# `extern "C" void whale_console_adapter_register()`.
set(WHALE_CONSOLE_ADAPTER_DIR "" CACHE PATH
    "Absolute path to an out-of-tree console adapter directory")
option(WHALE_ENABLE_CONSOLE_ADAPTER "Compile the out-of-tree console adapter" OFF)

if(WHALE_ENABLE_CONSOLE_ADAPTER)
    if(NOT WHALE_CONSOLE_ADAPTER_DIR)
        message(FATAL_ERROR
            "WHALE_ENABLE_CONSOLE_ADAPTER=ON requires WHALE_CONSOLE_ADAPTER_DIR to point "
            "at an out-of-tree adapter directory.")
    endif()
    if(NOT IS_DIRECTORY "${WHALE_CONSOLE_ADAPTER_DIR}")
        message(FATAL_ERROR
            "WHALE_CONSOLE_ADAPTER_DIR does not exist: ${WHALE_CONSOLE_ADAPTER_DIR}")
    endif()

    get_filename_component(_whale_public_root "${PROJECT_SOURCE_DIR}" REALPATH)
    get_filename_component(_whale_adapter_root "${WHALE_CONSOLE_ADAPTER_DIR}" REALPATH)
    cmake_path(IS_PREFIX _whale_public_root "${_whale_adapter_root}" _whale_adapter_inside_tree NORMALIZE)
    if(_whale_adapter_inside_tree OR _whale_adapter_root STREQUAL _whale_public_root)
        message(FATAL_ERROR
            "The console adapter must live outside the public tree; got "
            "${_whale_adapter_root} inside ${_whale_public_root}.")
    endif()
    if(NOT EXISTS "${_whale_adapter_root}/CMakeLists.txt")
        message(FATAL_ERROR
            "WHALE_CONSOLE_ADAPTER_DIR must contain a CMakeLists.txt: ${_whale_adapter_root}")
    endif()

    add_subdirectory("${_whale_adapter_root}" "${CMAKE_BINARY_DIR}/console-adapter")
    if(NOT TARGET whale_console_adapter)
        message(FATAL_ERROR
            "The out-of-tree adapter must define an object library named "
            "'whale_console_adapter'.")
    endif()
    target_link_libraries(whale_platform_services PRIVATE whale_console_adapter)
    target_compile_definitions(whale_platform_services PRIVATE WHALE_HAS_CONSOLE_ADAPTER=1)
    message(STATUS "Console adapter enabled from ${_whale_adapter_root}")
else()
    message(STATUS "Console adapter disabled; building the null (unsupported) backend")
endif()

if(WHALE_BUILD_GRAPHICS)
    add_library(whale_platform STATIC
        src/Window.cpp
    )

    target_include_directories(whale_platform PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    target_link_libraries(whale_platform PUBLIC
        whale_core
        whale_input
        ${WHALE_SDL3_TARGET}
    )
endif()

if(MSVC)
    target_compile_options(whale_platform_services PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    if(WHALE_BUILD_GRAPHICS)
        target_compile_options(whale_platform PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    endif()
else()
    target_compile_options(whale_platform_services PRIVATE -Wall -Wextra -Wpedantic -Werror)
    if(WHALE_BUILD_GRAPHICS)
        target_compile_options(whale_platform PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
endif()
