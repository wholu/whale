add_library(whale_cooker STATIC
    src/Cooker.cpp
    src/Json.cpp
    src/LodCook.cpp
    src/TextureCooker.cpp
)

target_include_directories(whale_cooker PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_cooker PUBLIC
    whale_asset
    whale_core
    meshoptimizer
)

if(WHALE_BUILD_ASTC)
    target_compile_definitions(whale_cooker PRIVATE WHALE_COOK_HAVE_ASTC=1)
    target_link_libraries(whale_cooker PRIVATE ${WHALE_ASTC_TARGET})
endif()

target_link_libraries(whale_cooker PRIVATE whale_bc7enc)

target_compile_features(whale_cooker PUBLIC cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_cooker PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_cooker PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(whale_cook src/Main.cpp)
target_link_libraries(whale_cook PRIVATE whale_cooker)

if(MSVC)
    target_compile_options(whale_cook PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_cook PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
