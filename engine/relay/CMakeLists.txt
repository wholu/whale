# Relay: deferred producer -> consumer state handoff. Lanes, streams, closed
# tick snapshots, move-only refcounted handles, consumer windows, reclaim and
# the retained-tick fuse. Graphics- and ECS-independent: depends only on
# whale_core, so the headless CI lane covers it.
add_library(whale_relay STATIC
    src/Relay.cpp
)

target_include_directories(whale_relay PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_relay PUBLIC cxx_std_${WHALE_CXX_STANDARD})

target_link_libraries(whale_relay
    PUBLIC whale_core
)

if(MSVC)
    target_compile_options(whale_relay PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_relay PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
