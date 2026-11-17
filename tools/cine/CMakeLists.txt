add_executable(whale_cine src/Main.cpp)

target_link_libraries(whale_cine PRIVATE
    whale_asset
    whale_core
)

target_compile_features(whale_cine PRIVATE cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_cine PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_cine PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
