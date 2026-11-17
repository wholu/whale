add_library(whale_cloth STATIC
    src/Cloth.cpp
    src/ClothCharacter.cpp
)

target_include_directories(whale_cloth PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_cloth PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Cloth is CPU-only and graphics-independent. It consumes skeleton palettes as
# plain Mat4 values, so it does not link the animation module.
target_link_libraries(whale_cloth PUBLIC whale_core)

if(MSVC)
    target_compile_options(whale_cloth PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_cloth PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
