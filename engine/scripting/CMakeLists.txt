add_library(whale_scripting STATIC
    src/HostFxr.cpp
    src/ScriptHost.cpp
)

target_include_directories(whale_scripting PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_scripting PUBLIC cxx_std_${WHALE_CXX_STANDARD})
target_link_libraries(whale_scripting PUBLIC whale_core)

# CoreCLR is loaded dynamically, so no import library or platform target is
# needed. The prototypes have no ECS, renderer, or graphics dependency yet.
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(whale_scripting PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
endif()

if(MSVC)
    target_compile_options(whale_scripting PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_scripting PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# M17.3: gameplay bindings, managed bootstrap, and hot reload. This target is
# scene-aware and is kept separate from the core-only host so the host still
# builds in the headless configuration.
add_subdirectory(gameplay)

