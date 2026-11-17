# Public-tree guard for the console seam (P4).
#
# The public tree may contain the interface in Console.h and its stub backend,
# but no platform-holder SDK material, adapter implementation, or NDA marker.
# The real adapter is compiled from WHALE_CONSOLE_ADAPTER_DIR, which CMake
# rejects when it points inside this source tree.
#
# Usage:
#   cmake -DSOURCE_DIR=<repo root> -P scripts/check-console-boundary.cmake

if(NOT DEFINED SOURCE_DIR)
    message(FATAL_ERROR "check-console-boundary.cmake requires -DSOURCE_DIR=<repo root>")
endif()

set(_whale_boundary_markers
    "WHALE_NDA_BEGIN"
    "WHALE_NDA_ONLY"
    "#include <whale/console/"
    "#include \"whale/console/"
)

set(_whale_boundary_path_patterns
    "/nda/"
    "/console_sdk/"
    "/console_sdk_"
    "/vendor_sdk/"
    "/_console_adapter/"
)

set(_whale_violations "")

file(GLOB_RECURSE _whale_public_files
    RELATIVE "${SOURCE_DIR}"
    "${SOURCE_DIR}/engine/*"
    "${SOURCE_DIR}/samples/*"
    "${SOURCE_DIR}/managed/*"
    "${SOURCE_DIR}/tests/*"
)

foreach(_whale_file IN LISTS _whale_public_files)
    string(TOLOWER "/${_whale_file}/" _whale_lower_path)
    foreach(_whale_pattern IN LISTS _whale_boundary_path_patterns)
        if(_whale_lower_path MATCHES "${_whale_pattern}")
            list(APPEND _whale_violations "forbidden path: ${_whale_file}")
        endif()
    endforeach()

    get_filename_component(_whale_extension "${_whale_file}" EXT)
    if(NOT _whale_extension MATCHES "^\\.(h|hpp|c|cc|cpp|cxx|inl|cmake|txt|md|cs|json)$")
        continue()
    endif()

    file(READ "${SOURCE_DIR}/${_whale_file}" _whale_contents)
    foreach(_whale_marker IN LISTS _whale_boundary_markers)
        string(FIND "${_whale_contents}" "${_whale_marker}" _whale_marker_index)
        if(NOT _whale_marker_index EQUAL -1)
            list(APPEND _whale_violations
                "forbidden marker '${_whale_marker}' in ${_whale_file}")
        endif()
    endforeach()
endforeach()

if(_whale_violations)
    list(REMOVE_DUPLICATES _whale_violations)
    string(REPLACE ";" "\n  " _whale_report "${_whale_violations}")
    message(FATAL_ERROR
        "Console/NDA boundary check failed:\n  ${_whale_report}\n"
        "Move adapter code outside the public tree and register it through "
        "WHALE_CONSOLE_ADAPTER_DIR.")
endif()

message(STATUS "Console boundary check: public tree is console-adapter free")
