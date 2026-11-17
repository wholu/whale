add_library(whale_plugin STATIC
    src/PluginApi.cpp
    src/PluginHost.cpp
    src/PluginManifest.cpp
)

target_include_directories(whale_plugin PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(whale_plugin PUBLIC cxx_std_${WHALE_CXX_STANDARD})

# The plugin host uses only core (logging, fixed-width types, assertions). It
# must build in the headless configuration so CI can exercise load/unload and
# ABI rejection without a GPU or window.
target_link_libraries(whale_plugin PUBLIC
    whale_core
    ${CMAKE_DL_LIBS}
)

if(MSVC)
    target_compile_options(whale_plugin PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_plugin PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
