add_library(whale_material STATIC
    src/ClosureModel.cpp
    src/MaterialCache.cpp
    src/MaterialCompiler.cpp
    src/MaterialDiagnostics.cpp
    src/MaterialEval.cpp
    src/MaterialClosureGraph.cpp
    src/MaterialGraph.cpp
    src/MaterialInstance.cpp
    src/MaterialSerialization.cpp
    src/MaterialParameterCollection.cpp
    src/MaterialPermutation.cpp
)

target_include_directories(whale_material PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_material PUBLIC
    whale_core
)

if(MSVC)
    target_compile_options(whale_material PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_material PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
