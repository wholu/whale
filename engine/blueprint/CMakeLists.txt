# Blueprint-lite: authoring graph, register bytecode compiler, VM, debugger,
# hot reload and the deterministic .whalebp format. Graphics-independent so the
# headless CI lane runs the full VM test suite.
add_library(whale_blueprint STATIC
    src/Compiler.cpp
    src/Debugger.cpp
    src/Graph.cpp
    src/GraphIO.cpp
    src/Runtime.cpp
    src/Types.cpp
    src/VM.cpp
)

target_include_directories(whale_blueprint PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_blueprint PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_blueprint PUBLIC whale_core)

if(MSVC)
    target_compile_options(whale_blueprint PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_blueprint PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
