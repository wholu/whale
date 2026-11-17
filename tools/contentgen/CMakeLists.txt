add_executable(whale_contentgen_check reader_check.cpp)
target_link_libraries(whale_contentgen_check PRIVATE whale_asset whale_mosaic)

if(MSVC)
    target_compile_options(whale_contentgen_check PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_contentgen_check PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
