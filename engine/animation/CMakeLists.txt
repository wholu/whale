add_library(whale_animation STATIC
    src/Blend.cpp
    src/Blend2D.cpp
    src/ControlRig.cpp
    src/Events.cpp
    src/FootGround.cpp
    src/FootPlacement.cpp
    src/Graph.cpp
    src/Ik.cpp
    src/Montage.cpp
    src/MotionBuild.cpp
    src/MotionDatabase.cpp
    src/MotionMatcher.cpp
    src/MotionQuery.cpp
    src/Player.cpp
    src/Pose.cpp
    src/Retarget.cpp
    src/Sampler.cpp
    src/Skeleton.cpp
    src/StateMachine.cpp
    src/Sync.cpp
)

target_include_directories(whale_animation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_animation PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Animation is deliberately graphics-independent: it owns skeletons, poses,
# clips, sampling, blending, state machines, and IK math only.
target_link_libraries(whale_animation PUBLIC whale_core)

if(MSVC)
    target_compile_options(whale_animation PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_animation PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
