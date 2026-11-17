# Keystone: registry of authored world slots with priority-preemptive claiming.
# Graphics- and ECS-independent: depends only on whale_core, so the headless CI
# lane and any future scene/editor bridge can use it without a GPU.
add_library(whale_keystone STATIC
    src/Keystone.cpp
    src/KeystoneQuery.cpp
)

target_include_directories(whale_keystone PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_keystone PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_keystone
    PUBLIC whale_core
)

if(MSVC)
    target_compile_options(whale_keystone PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_keystone PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
