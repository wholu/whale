# Rust host tool: whale_asset_audit.
#
# This target is a process-level tool. It intentionally does not link whale_asset,
# whale_core, or any engine library, and no engine target depends on it. The
# future WHALE_BUILD_RUST_SAFETY staticlib leaf is a separate decision documented
# in docs/rust-tools.md.

find_program(WHALE_CARGO_EXECUTABLE cargo)
if(NOT WHALE_CARGO_EXECUTABLE)
    message(STATUS "cargo not found; skipping Rust host tools (WHALE_BUILD_RUST_TOOLS=ON)")
    return()
endif()

# Cross builds would produce a host-architecture binary in the target bin
# directory. Rust tools are host tools, so skip them for cross targets instead
# of publishing a misleading executable.
if(CMAKE_CROSSCOMPILING OR CMAKE_CXX_COMPILER_TARGET MATCHES "aarch64|arm64")
    message(STATUS "cross-compiling; skipping host-only Rust tools")
    return()
endif()

set(WHALE_RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/rust")
set(WHALE_RUST_AUDIT_BINARY
    "${WHALE_RUST_TARGET_DIR}/release/whale_asset_audit${CMAKE_EXECUTABLE_SUFFIX}")
set(WHALE_RUST_AUDIT_OUTPUT
    "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/whale_asset_audit${CMAKE_EXECUTABLE_SUFFIX}")

file(GLOB_RECURSE WHALE_RUST_AUDIT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.rs"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.rs"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/builders/*.rs"
)

add_custom_command(
    OUTPUT "${WHALE_RUST_AUDIT_OUTPUT}"
    COMMAND ${CMAKE_COMMAND} -E env
        "CARGO_TARGET_DIR=${WHALE_RUST_TARGET_DIR}"
        "${WHALE_CARGO_EXECUTABLE}" build
            --release
            --locked
            --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${WHALE_RUST_AUDIT_BINARY}"
        "${WHALE_RUST_AUDIT_OUTPUT}"
    DEPENDS
        ${WHALE_RUST_AUDIT_SOURCES}
        "${CMAKE_SOURCE_DIR}/Cargo.toml"
        "${CMAKE_SOURCE_DIR}/Cargo.lock"
        "${CMAKE_SOURCE_DIR}/rust-toolchain.toml"
        "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
    COMMENT "Building Rust asset auditor (whale_asset_audit)"
    VERBATIM
)

add_custom_target(whale_asset_audit ALL DEPENDS "${WHALE_RUST_AUDIT_OUTPUT}")
