# Negative fixtures for the plugin ABI tests. Each is a real shared library so
# the host exercises dynamic loading, symbol lookup, and descriptor validation
# rather than a mocked loader.
set(WHALE_PLUGIN_FIXTURE_DIR "${CMAKE_BINARY_DIR}/plugins/fixtures")
file(MAKE_DIRECTORY "${WHALE_PLUGIN_FIXTURE_DIR}")

add_custom_target(whale_plugin_fixtures)

function(whale_add_plugin_fixture name)
    set(target "whale_plugin_fixture_${name}")
    add_library(${target} SHARED "${CMAKE_CURRENT_SOURCE_DIR}/${name}/${name}.cpp")
    target_include_directories(${target} PRIVATE
        ${CMAKE_SOURCE_DIR}/engine/plugin/include
    )
    target_compile_definitions(${target} PRIVATE WHALE_PLUGIN_EXPORTS)
    target_compile_features(${target} PRIVATE cxx_std_${WHALE_CXX_STANDARD})
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME ${name}
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    set(manifest_dir "${WHALE_PLUGIN_FIXTURE_DIR}/${name}")
    file(MAKE_DIRECTORY "${manifest_dir}")
    file(GENERATE
        OUTPUT "${manifest_dir}/plugin.json"
        CONTENT "{
    \"name\": \"${name}\",
    \"version\": \"0.0.0\",
    \"entry\": \"whale_plugin_query\",
    \"binary\": \"$<TARGET_FILE:${target}>\",
    \"abi\": { \"min\": 1, \"max\": 1 },
    \"platforms\": [ \"windows-x64\", \"windows-arm64\", \"linux-x64\", \"linux-arm64\", \"macos-universal\" ]
}
"
    )

    add_dependencies(whale_plugin_fixtures ${target})
endfunction()

whale_add_plugin_fixture(bad_abi)
whale_add_plugin_fixture(bad_hash)
whale_add_plugin_fixture(missing_entry)
whale_add_plugin_fixture(registration_fault)
