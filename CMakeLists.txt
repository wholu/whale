cmake_minimum_required(VERSION 3.28)

project(whale VERSION 0.1.0 LANGUAGES CXX)

include(CheckCXXCompilerFlag)
set(WHALE_CXX_STANDARD 23)
if(CMAKE_CXX_COMPILER_ID MATCHES "MSVC")
    check_cxx_compiler_flag("/std:c++latest" WHALE_MSVC_HAS_CXX26)
    if(WHALE_MSVC_HAS_CXX26)
        set(WHALE_CXX_STANDARD 26)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    check_cxx_compiler_flag("-std=c++2b" WHALE_GNUCXX_HAS_CXX26)
    if(WHALE_GNUCXX_HAS_CXX26)
        set(WHALE_CXX_STANDARD 26)
    endif()
else()
    set(WHALE_CXX_STANDARD 26)
endif()
set(CMAKE_CXX_STANDARD ${WHALE_CXX_STANDARD})
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
message(STATUS "Selected C++ standard: ${WHALE_CXX_STANDARD}")

# No target uses C++20 modules, but CMake's default dependency scan still runs
# clang-scan-deps for every translation unit. On Windows ninja wraps that rule
# in cmd.exe, whose 8191-character limit targets such as whale_tests now exceed
# (each fixture path is a -D). Skipping the scan is behaviour-neutral here and
# keeps long test command lines working.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Release artifacts must not record the build host's checkout path. `__FILE__`
# is compiled out with asserts in Release, but WHALE_VERIFY and debug info can
# still carry absolute paths; map them to relative ones. Package verification
# (scripts/package.py --forbid-substring) checks the result.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(
        "$<$<CONFIG:Release>:-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.>"
        "$<$<CONFIG:Release>:-ffile-prefix-map=${CMAKE_BINARY_DIR}=build>"
    )
endif()

# GCC 15 promotes a set of diagnostics to errors that are false positives once
# libstdc++'s own headers are inlined into engine code: the optimiser loses the
# alias relationship between a heap region and the writes into it
# (-Wstringop-overflow, -Warray-bounds, -Wmaybe-uninitialized), and rejects
# byte-wise copies between layout-compatible records (-Wclass-memaccess).
# Clang does not diagnose either class. Suppress them for GNU only so the strict
# per-module -Werror policy stays intact for the diagnostics that matter.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    add_compile_options(
        -Wno-stringop-overflow
        -Wno-array-bounds
        -Wno-maybe-uninitialized
        -Wno-class-memaccess
    )
endif()

option(WHALE_BUILD_TESTS "Build whale unit tests" ON)
option(WHALE_BUILD_GRAPHICS "Build platform, RHI, and GPU samples" ON)
option(WHALE_BUILD_SAMPLES "Build whale samples" ON)
option(WHALE_BUILD_SCRIPTING "Build the managed scripting host prototype" ON)
option(WHALE_BUILD_TOOLS "Build offline tools such as the asset cooker" ON)
# Host-only Rust leaf tools. Nothing under engine/ or the runtime links Rust;
# the CMake target builds a CLI and copies it beside the C++ tools. The
# subdirectory checks for cargo and skips with a status message when absent.
option(WHALE_BUILD_RUST_TOOLS "Build Rust host tools (requires cargo)" ON)
option(WHALE_BUILD_FUZZ "Build the graphics-independent corpus fuzzer" ON)
option(WHALE_BUILD_NET "Build the networking module (transport, channels, replication)" ON)

# Build-speed lane: inject paths relative to the CTest
# working directory instead of absolute checkout paths, so ccache keys are
# worktree-independent. Off by default: tests then run from any directory.
option(WHALE_SHARED_PATHS "Normalize injected test paths for cross-worktree ccache reuse" OFF)

# Image-level perceptual gate. Off by default: capturing
# 1280x720 hero frames needs a Vulkan device and the references are pinned to a
# GPU/driver pair. CI enables it explicitly and selects the threshold column.
option(WHALE_VISUAL_GOLDEN "Run the opt-in image-level visual golden CTest" OFF)
option(WHALE_VISUAL_GOLDEN_TOLERANT
    "Use the cross-GPU MAE/SSIM thresholds for the visual golden CTest" OFF)

# Wall-clock performance assertions in the unit suite. OFF by default: the
# default `whale_tests` run must pass on a loaded build machine. `whale_tests
# --perf` or WHALE_PERF_TESTS=1 enables the timing budgets for one run without
# reconfiguring; deterministic checks always run.
option(WHALE_PERF_TESTS "Run wall-clock performance assertions in whale_tests" OFF)

# Optional: link-time optimization is worth measuring, but it lengthens every
# build and hides symbols in stack traces, so Release does not use it by default.
option(WHALE_ENABLE_LTO "Enable interprocedural optimization in Release" OFF)

if(WHALE_ENABLE_LTO)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

option(WHALE_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(WHALE_SANITIZE_THREAD
    "Build with ThreadSanitizer (GCC/Clang on Linux/macOS; not combinable with WHALE_SANITIZE)" OFF)

if(WHALE_SANITIZE AND WHALE_SANITIZE_THREAD)
    message(FATAL_ERROR
        "WHALE_SANITIZE and WHALE_SANITIZE_THREAD cannot be combined; ASan and TSan "
        "instrument incompatible runtimes. Use separate build directories.")
endif()

if(WHALE_SANITIZE)
    if(MSVC)
        add_compile_options(/fsanitize=address /Zi)
        add_link_options(/fsanitize=address)
    elseif(WIN32)
        # clang++ targets the MSVC ABI on Windows and ships only the ASan
        # runtime there. UBSan has no supported Windows runtime, so the Windows
        # job is ASan-only.
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    else()
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
        add_link_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
        add_compile_definitions(_GLIBCXX_ASSERTIONS FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
    endif()
endif()

if(WHALE_SANITIZE_THREAD)
    if(MSVC OR WIN32)
        message(FATAL_ERROR
            "WHALE_SANITIZE_THREAD needs a supported TSan runtime; use the Linux "
            "or macOS configuration.")
    endif()
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=thread -fno-omit-frame-pointer -g)
endif()

# Optional platform capability stubs. They are inert on desktop unless a caller
# requests them through whale::FeatureFlags; the switches exist so constrained
# targets can remove the code entirely. Both default ON so the normal build and
# CI cover the stub translation units.
option(WHALE_ENABLE_MOBILE_RENDERER "Compile the forward mobile renderer stub" ON)
option(WHALE_ENABLE_VR_STEREO "Compile the VR stereo stub" ON)

if(WHALE_BUILD_SAMPLES AND NOT WHALE_BUILD_GRAPHICS)
    message(FATAL_ERROR "WHALE_BUILD_SAMPLES requires WHALE_BUILD_GRAPHICS")
endif()

# Keep binaries in a predictable place on every generator.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# Asset import/cook dependencies (cgltf, stb, meshoptimizer) have no graphics or
# platform dependency and must be available with WHALE_BUILD_GRAPHICS=OFF.
include(cmake/AssetDependencies.cmake)

# Physics has no graphics dependency, so Jolt is always available.
include(cmake/PhysicsDependencies.cmake)

# Recast/Detour back the navigation module and are equally graphics-free.
include(cmake/NavigationDependencies.cmake)

# miniaudio supplies the device and decoders; the mixer is engine code. Audio
# must build with the graphics stack disabled, so this is unconditional.
include(cmake/AudioDependencies.cmake)

if(WHALE_BUILD_GRAPHICS)
    include(cmake/Dependencies.cmake)
endif()

add_subdirectory(engine)

# Sample native plugin (plugins/hello). It links only the C ABI header and is
# built whenever samples or tests are enabled; the plugin ABI tests load it.
if(WHALE_BUILD_TESTS OR WHALE_BUILD_SAMPLES)
    add_subdirectory(plugins)
endif()

if(WHALE_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

# Bindgen reads the reflection registry and emits the C ABI, C# mirrors, and
# schema manifest. It is graphics-independent and builds on every desktop lane.
add_subdirectory(tools/bindgen)

if(WHALE_BUILD_TESTS)
    enable_testing()
endif()

if(WHALE_BUILD_FUZZ)
    add_subdirectory(fuzz)
endif()

if(WHALE_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(WHALE_BUILD_SAMPLES)
    add_subdirectory(samples)
add_subdirectory(games)
endif()

# Optional `whale_package` target (Linux tar.gz / macOS .app). Added last because
# it depends on sample targets; the scripts themselves are host-independent.
include(cmake/Packaging.cmake)
