add_executable(whale_pak src/Main.cpp)

target_link_libraries(whale_pak PRIVATE
    whale_asset
    whale_core
)

target_compile_features(whale_pak PRIVATE cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_pak PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_pak PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
