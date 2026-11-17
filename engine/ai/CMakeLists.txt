add_library(whale_ai STATIC
    src/Blackboard.cpp
    src/BehaviorTree.cpp
    src/BehaviorTreeRuntime.cpp
    src/BehaviorTreeSerialization.cpp
    src/Eqs.cpp
)

target_include_directories(whale_ai PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_ai PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# The AI runtime is graphics- and ECS-independent. It borrows a NavMesh for
# MoveTo/EQS path queries and exposes callbacks for everything else, so scene
# can depend on ai without ai depending on scene.
target_link_libraries(whale_ai
    PUBLIC whale_core whale_navigation
)

if(MSVC)
    target_compile_options(whale_ai PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_ai PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
