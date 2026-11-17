add_library(whale_golden_support STATIC
    src/Image.cpp
)

target_include_directories(whale_golden_support PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_golden_support PUBLIC
    whale_core
    whale_asset
    whale_stb
)

if(MSVC)
    target_compile_options(whale_golden_support PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_golden_support PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
