# The software RHI backend: a CPU rasterizer behind the same factory pair.
#
# It depends only on whale_rhi and the core math, so it links everywhere and
# needs no device - which is what makes the headless rendering lane real.

add_library(whale_rhi_software STATIC
    src/SoftwareBackend.cpp
)

target_include_directories(whale_rhi_software PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_rhi_software PUBLIC
    whale_rhi
)

target_compile_features(whale_rhi_software PUBLIC cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_rhi_software PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_rhi_software PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# A backend whose registration is a static initializer only lands if something
# pulls its object out of the archive; consumers attach it through this target
# so the whole-archive rule applies.
add_library(whale_rhi_software_backend INTERFACE)
# An INTERFACE target linking a static library carries the archive but not the
# headers, so the include path is stated here rather than inherited.
target_include_directories(whale_rhi_software_backend INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(whale_rhi_software_backend INTERFACE WHALE_TESTS_LINK_SOFTWARE_BACKEND=1)
target_link_libraries(whale_rhi_software_backend INTERFACE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,whale_rhi_software>"
    whale_rhi_software)
