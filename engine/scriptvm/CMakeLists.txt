# Elan: lexer, parser, type checker, bytecode compiler, stack VM, disassembler,
# versioned .whalebc serializer, host registry and hot reload. Graphics-free and
# deterministic; depends only on whale_core.
add_library(whale_scriptvm STATIC
    src/Bytecode.cpp
    src/Compiler.cpp
    src/Host.cpp
    src/HotReload.cpp
    src/Lexer.cpp
    src/Parser.cpp
    src/Types.cpp
    src/VM.cpp
)

target_include_directories(whale_scriptvm PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_scriptvm PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_scriptvm PUBLIC whale_core)

if(MSVC)
    target_compile_options(whale_scriptvm PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_scriptvm PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
