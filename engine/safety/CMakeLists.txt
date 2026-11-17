# Safety: the Rust seam. Two paths answer one question about a cooked asset.
#
# Path A (bridge) is opt-in: WHALE_BUILD_RUST_SAFETY=ON imports the Rust staticlib
# through Corrosion and links it here, so the engine can audit asset bytes
# in-process through the versioned C ABI in engine/safety/include/whale_safety_abi.h.
#
# Path B (process) needs no linking: the standalone auditor binary
# (tools/rs/asset-audit, built by WHALE_BUILD_RUST_TOOLS) answers from its exit
# code, and the differential helper compares the two.
#
# OFF for both leaves a Rust-free engine: whale_safety still builds, and
# bridge_available() / process_available() return false.

option(WHALE_BUILD_RUST_SAFETY "link the Rust safety staticlib into the engine" OFF)

# Fuzz targets and tests need to see the switch in the root scope: the engine
# subdirectory is processed before fuzz/, so the variable is visible there.
set(WHALE_BUILD_RUST_SAFETY "${WHALE_BUILD_RUST_SAFETY}" PARENT_SCOPE)

add_library(whale_safety STATIC
    src/Safety.cpp
)

target_include_directories(whale_safety PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_safety PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_safety
    PUBLIC whale_core
)

if(WHALE_BUILD_RUST_SAFETY)
    if(APPLE)
        if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
            set(Rust_CARGO_TARGET aarch64-apple-darwin CACHE STRING "Rust target triple" FORCE)
        elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
            set(Rust_CARGO_TARGET x86_64-apple-darwin CACHE STRING "Rust target triple" FORCE)
        elseif(CMAKE_OSX_ARCHITECTURES MATCHES ";")
            message(FATAL_ERROR
                "The Rust safety bridge must be configured for one macOS architecture at a time. "
                "Configure arm64 and x86_64 builds separately.")
        endif()
    endif()

    include(FetchContent)
    FetchContent_Declare(
        Corrosion
        GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
        GIT_TAG v0.5.2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(Corrosion)

    corrosion_import_crate(
        MANIFEST_PATH "${PROJECT_SOURCE_DIR}/Cargo.toml"
        CRATES whale-safety
        CRATE_TYPES staticlib
        FLAGS --locked
    )
    target_link_libraries(whale_safety PRIVATE whale_safety_rust-static)
    target_compile_definitions(whale_safety PUBLIC WHALE_BUILD_RUST_SAFETY=1)
else()
    # The OFF build must stay Rust-free: the bridge entry points compile to
    # "not available" and the differential helper degrades to one path.
    # PUBLIC so a consumer of the header can compile the right branch; the
    # engine link stays Rust-free either way.
    target_compile_definitions(whale_safety PUBLIC WHALE_BUILD_RUST_SAFETY=0)
endif()

if(MSVC)
    target_compile_options(whale_safety PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_safety PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()


