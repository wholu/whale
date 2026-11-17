add_library(whale_reflection STATIC
    src/FieldAccess.cpp
    src/Reflect.cpp
    src/Registry.cpp
)

target_include_directories(whale_reflection PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_reflection PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Reflection is deliberately core-only: metadata, stable ids, field access, and
# visitor hooks. It has no scene, RHI, platform, or scripting dependency, so it
# builds and tests with WHALE_BUILD_GRAPHICS=OFF.
target_link_libraries(whale_reflection PUBLIC whale_core)

if(MSVC)
    target_compile_options(whale_reflection PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_reflection PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
