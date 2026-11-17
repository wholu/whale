add_library(whale_input STATIC
    src/ActionMap.cpp
    src/InputSource.cpp
    src/InputSystem.cpp
    src/Key.cpp
)

target_include_directories(whale_input PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_input PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# Input is graphics-independent: mapping, deadzones, and device state only.
# The SDL3 translation layer lives in whale_platform. PlayerIntent carries a
# reflection block so gameplay scripts see the same type the simulation reads.
target_link_libraries(whale_input PUBLIC whale_core whale_reflection)

if(MSVC)
    target_compile_options(whale_input PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_input PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
