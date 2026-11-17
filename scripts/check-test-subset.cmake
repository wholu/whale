# Validates the test source list recorded by tests/CMakeLists.txt.
#
# This is the CMake-level half of the WHALE_TEST_SUBSET contract: a subset must
# contain the test main and the out-of-line GPU lock, every requested path must
# exist on disk and be part of the enabled suite, and the list must not contain
# duplicates. It does not compile or run anything, so it is safe on every lane
# including headless CI.
#
# Usage:
#   cmake -DWHALE_TEST_SUBSET=a.cpp;b.cpp \
#         -DWHALE_TEST_SOURCES_FILE=build/tests/whale_test_sources.txt \
#         -DWHALE_TESTS_DIR=<source>/tests \
#         -P scripts/check-test-subset.cmake

if(NOT DEFINED WHALE_TEST_SOURCES_FILE OR NOT EXISTS "${WHALE_TEST_SOURCES_FILE}")
    message(FATAL_ERROR
        "WHALE_TEST_SOURCES_FILE is not set or does not exist: '${WHALE_TEST_SOURCES_FILE}'")
endif()

file(READ "${WHALE_TEST_SOURCES_FILE}" _whale_contents)
string(REPLACE "\n" ";" _whale_sources "${_whale_contents}")
string(REPLACE "\r" ";" _whale_sources "${_whale_sources}")
list(REMOVE_ITEM _whale_sources "")
if(NOT _whale_sources)
    message(FATAL_ERROR "whale_tests has no sources; the recorded list is empty")
endif()

# `main.cpp` is always compiled, by contract. The out-of-line GPU lock
# (`unit/rhi/gpu_test_context.cpp`) is compiled only behind WHALE_BUILD_GRAPHICS -
# the headless preset has no RHI target to include against - so a headless lane's
# recorded list legitimately omits it. Requiring it unconditionally made every
# headless core/linux-x64 run fail the manifest gate with no code change involved.
set(_whale_required main.cpp)
if(WHALE_BUILD_GRAPHICS)
    list(APPEND _whale_required unit/rhi/gpu_test_context.cpp)
endif()
foreach(_whale_required IN LISTS _whale_required)
    if(NOT _whale_required IN_LIST _whale_sources)
        message(FATAL_ERROR
            "whale_tests must always compile support source '${_whale_required}' (missing from the resolved list)")
    endif()
endforeach()

set(_whale_seen)
foreach(_whale_entry IN LISTS WHALE_TEST_SUBSET)
    string(STRIP "${_whale_entry}" _whale_entry)
    if(_whale_entry STREQUAL "")
        continue()
    endif()
    string(REPLACE "\\" "/" _whale_entry "${_whale_entry}")

    if(NOT WHALE_TESTS_DIR)
        message(FATAL_ERROR "WHALE_TESTS_DIR is required to validate a subset")
    endif()
    if(NOT EXISTS "${WHALE_TESTS_DIR}/${_whale_entry}")
        message(FATAL_ERROR "WHALE_TEST_SUBSET entry does not exist: '${_whale_entry}'")
    endif()
    if(NOT _whale_entry IN_LIST _whale_sources)
        message(FATAL_ERROR
            "WHALE_TEST_SUBSET entry '${_whale_entry}' is not compiled into whale_tests "
            "(wrong feature flag or spelling)")
    endif()
    if(_whale_entry IN_LIST _whale_seen)
        message(FATAL_ERROR "WHALE_TEST_SUBSET lists '${_whale_entry}' more than once")
    endif()
    list(APPEND _whale_seen "${_whale_entry}")
endforeach()

list(LENGTH _whale_sources _whale_count)
if(WHALE_TEST_SUBSET)
    list(LENGTH _whale_seen _whale_requested)
    message(STATUS
        "whale_test_subset: OK (${_whale_requested} requested, ${_whale_count} total including support)")
else()
    message(STATUS "whale_test_subset: OK (full suite, ${_whale_count} source(s))")
endif()
