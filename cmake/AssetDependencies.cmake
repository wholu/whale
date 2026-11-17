include(FetchContent)

# glTF 2.0 parsing: header-only, pinned to v1.14.
FetchContent_Declare(
    cgltf
    GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
    GIT_TAG v1.14
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(cgltf)

if(NOT TARGET cgltf)
    add_library(cgltf INTERFACE)
    target_include_directories(cgltf INTERFACE "${cgltf_SOURCE_DIR}")
endif()

# stb_image: header-only, pinned to a master commit because the repository has no tags.
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 003501f6d7a8668ce8b6d875e34dd97ad0d5d5b5
    GIT_SHALLOW FALSE
)
FetchContent_MakeAvailable(stb)

add_library(whale_stb INTERFACE)
target_include_directories(whale_stb INTERFACE "${stb_SOURCE_DIR}")

# meshoptimizer (MIT): meshlet clustering for the cooker. It has no graphics or
# platform dependency, so it is available with WHALE_BUILD_GRAPHICS=OFF.
set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG v0.25
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(meshoptimizer)

if(NOT TARGET meshoptimizer)
    message(FATAL_ERROR "meshoptimizer target not found after FetchContent")
endif()

# zstd (BSD-3-Clause): per-entry compression for the WHLPAK container. Pinned
# to a release tag; programs, tests, shared libraries, and multithreading are
# disabled so images stay byte-identical across hosts and thread counts.
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG v1.5.7
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR build/cmake
)
FetchContent_MakeAvailable(zstd)

if(TARGET zstd::libzstd_static)
    add_library(whale_zstd INTERFACE)
    target_link_libraries(whale_zstd INTERFACE zstd::libzstd_static)
elseif(TARGET libzstd_static)
    add_library(whale_zstd INTERFACE)
    target_link_libraries(whale_zstd INTERFACE libzstd_static)
else()
    message(FATAL_ERROR "zstd static target not found after FetchContent")
endif()

# bc7enc_rdo (MIT / public domain, Richard Geldreich): pinned BC7 block encoder
# and the matching software decoder used by tests. The repository has no tags,
# so it is pinned to a commit. We build only the two translation units we need;
# the upstream CMake target always builds its CLI and tests.
FetchContent_Declare(
    bc7enc_rdo
    GIT_REPOSITORY https://github.com/richgel999/bc7enc_rdo.git
    GIT_TAG b9438627eef73a1157e84201b6fa6eb2ffd6d9f0
    GIT_SHALLOW FALSE
)
if(POLICY CMP0169)
    cmake_policy(PUSH)
    cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_GetProperties(bc7enc_rdo)
if(NOT bc7enc_rdo_POPULATED)
    FetchContent_Populate(bc7enc_rdo)
endif()
if(POLICY CMP0169)
    cmake_policy(POP)
endif()

add_library(whale_bc7enc STATIC
    ${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp
    ${bc7enc_rdo_SOURCE_DIR}/bc7decomp.cpp
)
target_include_directories(whale_bc7enc PUBLIC ${bc7enc_rdo_SOURCE_DIR})
# Third-party code is not warning-clean; keep the project's /W4 -Werror policy
# for our own translation units.
if(MSVC)
    target_compile_options(whale_bc7enc PRIVATE /W0)
else()
    target_compile_options(whale_bc7enc PRIVATE -w -fno-strict-aliasing)
endif()

# Optional ASTC encoder. Off by default: BC7/BC5/RGBA8 cover desktop and the
# container already understands ASTC payloads.
option(WHALE_BUILD_ASTC "Build ASTC texture cooking through pinned astcenc" OFF)
if(WHALE_BUILD_ASTC)
    set(ASTCENC_CLI OFF CACHE BOOL "" FORCE)
    set(ASTCENC_UNITTEST OFF CACHE BOOL "" FORCE)
    set(ASTCENC_INVARIANCE ON CACHE BOOL "" FORCE)
    set(ASTCENC_DECOMPRESSOR OFF CACHE BOOL "" FORCE)
    set(ASTCENC_SHAREDLIB OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        astcenc
        GIT_REPOSITORY https://github.com/ARM-software/astc-encoder.git
        GIT_TAG 4.8.0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(astcenc)
    set(WHALE_ASTC_TARGET "")
    foreach(candidate
            astcenc-native-static
            astcenc-avx2-static
            astcenc-sse4.1-static
            astcenc-sse2-static
            astcenc-neon-static
            astcenc-none-static)
        if(TARGET ${candidate})
            set(WHALE_ASTC_TARGET ${candidate})
            break()
        endif()
    endforeach()
    if(NOT WHALE_ASTC_TARGET)
        message(FATAL_ERROR "WHALE_BUILD_ASTC=ON but no astcenc static target was produced")
    endif()
    # Newer clang promotes the astcenc flag combination
    # (-ffp-model=precise plus -ffp-contract=off) to a warning, and astcenc
    # builds with -Werror. Append the suppression after astcenc's own flags.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${WHALE_ASTC_TARGET} PRIVATE -Wno-overriding-option)
    endif()
endif()
