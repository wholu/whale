# The hello plugin is a shared library with no engine link. It demonstrates
# the complete boundary: one system, several commands, initialize/shutdown,
# host allocation, and stub ECS/asset queries.
add_library(whale_plugin_hello SHARED hello.cpp)

target_include_directories(whale_plugin_hello PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/plugin/include
)

target_compile_definitions(whale_plugin_hello PRIVATE WHALE_PLUGIN_EXPORTS)

target_compile_features(whale_plugin_hello PRIVATE cxx_std_${WHALE_CXX_STANDARD})

set_target_properties(whale_plugin_hello PROPERTIES
    OUTPUT_NAME hello
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(MSVC)
    target_compile_options(whale_plugin_hello PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_plugin_hello PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Keep the manifest and library in one directory. The manifest omits "binary",
# so the host resolves the platform default (hello.dll, libhello.so, or
# libhello.dylib) relative to plugin.json.
set(WHALE_PLUGIN_HELLO_DIR "${CMAKE_BINARY_DIR}/plugins/hello")
file(MAKE_DIRECTORY "${WHALE_PLUGIN_HELLO_DIR}")

# configure_file tracks plugin.json so a manifest edit refreshes the staged
# copy without waiting for the library to relink.
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/plugin.json"
               "${WHALE_PLUGIN_HELLO_DIR}/plugin.json"
               COPYONLY)

add_custom_command(TARGET whale_plugin_hello POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:whale_plugin_hello>"
        "${WHALE_PLUGIN_HELLO_DIR}/$<TARGET_FILE_NAME:whale_plugin_hello>"
    COMMENT "Staging sample plugin hello in ${WHALE_PLUGIN_HELLO_DIR}"
    VERBATIM
)
