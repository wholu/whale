# The null RHI backend: a real backend that answers support and refuses to
# build a device, registered through the same factory pair as Vulkan.
#
# It has no dependency on Vulkan or SDL, so it builds everywhere and links
# nowhere near a device - which is what makes the headless lane honest.

add_library(whale_rhi_null STATIC
    src/NullBackend.cpp
)

target_include_directories(whale_rhi_null PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_rhi_null PUBLIC
    whale_rhi
)

target_compile_features(whale_rhi_null PUBLIC cxx_std_${WHALE_CXX_STANDARD})

if(MSVC)
    target_compile_options(whale_rhi_null PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_rhi_null PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# A backend whose registration is a static initializer is only linked in if
# something pulls its object out of the archive; consumers that want the null
# backend attach it through this target so the whole-archive rule applies.
add_library(whale_rhi_null_backend INTERFACE)
target_compile_definitions(whale_rhi_null_backend INTERFACE WHALE_TESTS_LINK_NULL_BACKEND=1)
target_link_libraries(whale_rhi_null_backend INTERFACE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,whale_rhi_null>"
    whale_rhi_null)
