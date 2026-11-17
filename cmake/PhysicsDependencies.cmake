# Jolt Physics is required by the engine even when the graphics stack is
# disabled, so it is fetched independently from cmake/Dependencies.cmake.
include(FetchContent)

# Only the runtime library is interesting to whale. The Jolt CMake project
# automatically skips its applications when included as a subdirectory, but we
# force the switches anyway so a future upstream change cannot pull in samples.
set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_TEST_FRAMEWORK OFF CACHE BOOL "" FORCE)

# whale uses single-precision world space and compiles with exceptions off.
set(DOUBLE_PRECISION OFF CACHE BOOL "" FORCE)
set(CPP_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
# RTTI stays ON for Jolt specifically: JPH_DEBUG_RENDERER (forced on below) makes
# Jolt's DebugRenderer a polymorphic class with a virtual destructor, and the
# engine's whale::physics::LineDebugRenderer derives from it. With -fno-rtti the
# base emits no typeinfo, so every consumer link fails with
# `undefined reference to typeinfo for JPH::DebugRenderer`. Exceptions and RTTI
# are independent switches; only the RTTI one has to move.
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE ON CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DISTRIBUTION OFF CACHE BOOL "" FORCE)
set(USE_ASSERTS ON CACHE BOOL "" FORCE)

# Keep the third-party build lean and independent from GPU SDKs and LTO.
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG v5.6.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR Build
)
FetchContent_MakeAvailable(JoltPhysics)

if(NOT TARGET Jolt::Jolt AND NOT TARGET Jolt)
    message(FATAL_ERROR "Jolt target not found after FetchContent")
endif()

# Jolt enables its debug renderer only for Debug/Release/ReleaseASAN/ReleaseUBSAN/ReleaseTSAN. The default
# developer configuration here is RelWithDebInfo, which is not on that list, so `PhysicsWorld::debug_draw`
# compiled to an empty function and the debug line list stayed empty while everything still linked. The switch
# is forced on for every configuration: it adds methods only (no member fields), so the ABI stays put, and
# Jolt itself must see the same definition or its draw entry points would not exist.
if(TARGET Jolt)
    target_compile_definitions(Jolt PUBLIC JPH_DEBUG_RENDERER)
else()
    target_compile_definitions(Jolt::Jolt INTERFACE JPH_DEBUG_RENDERER)
endif()
