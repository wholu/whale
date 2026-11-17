# The RHI seam, enforced by the build.
#
# `whale_rhi` is the interface: the public headers, the backend registry and
# Device's lifecycle. It contains no backend object, and a target that links
# only it cannot create a device.
#
# `whale_rhi_vulkan` is the Vulkan backend. It registers itself with the registry
# through the factory pair (VulkanBackend.cpp); adding a second backend means
# adding a library here, never editing this file's interface side.
#
# `whale_rhi_backend` is the convenience target consumers use when they need a
# device: interface plus every backend.

# The null backend: a real backend that answers support and refuses a device,
# so a headless lane is a configuration rather than a special path.
add_subdirectory(null)

# The software backend: a CPU rasterizer behind the same factory pair, which is
# what makes a headless lane that actually renders.
add_subdirectory(software)

add_library(whale_rhi STATIC
    src/Device.cpp
    src/BackendRegistry.cpp
    src/SoftwareFramebuffer.cpp
    src/RayTracingPipeline.cpp
    src/ImplicitWriteTracker.cpp
)

target_include_directories(whale_rhi PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(whale_rhi PUBLIC
    whale_core
    whale_profiling
)

if(MSVC)
    target_compile_options(whale_rhi PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_rhi PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# The Vulkan backend needs the Vulkan loader AND SDL3 (its platform surface), so it
# stays behind the graphics gate. The rest of this module - whale_rhi itself - is
# API-only and builds headless, which is what lets whale_renderer exist without a
# device backend.
if(WHALE_BUILD_GRAPHICS)
add_library(whale_rhi_vulkan STATIC
    src/MobileVulkan.cpp
    src/VulkanDevice.cpp
    src/VulkanDeviceQueries.cpp
    src/VulkanDeviceInit.cpp
    src/VulkanDeviceCreate.cpp
    src/VulkanDeviceSwapchain.cpp
    src/VulkanBackendFactory.cpp
    src/VulkanDeviceBindless.cpp
    src/VulkanBackend.cpp
    src/VulkanCommandList.cpp
    src/VulkanBuffers.cpp
    src/VulkanPipelines.cpp
    src/VulkanReadback.cpp
    src/VulkanRayTracing.cpp
    src/VulkanQueries.cpp
    src/VulkanSamplers.cpp
    src/VulkanDescriptors.cpp
    src/VulkanTextures.cpp
    src/VulkanCommandListFrame.cpp
    src/VulkanFormats.cpp
    src/VulkanLayoutMap.cpp
)

target_include_directories(whale_rhi_vulkan PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(whale_rhi_vulkan PUBLIC
    whale_rhi
    Vulkan::Vulkan
    ${WHALE_SDL3_TARGET}
)

if(MSVC)
    target_compile_options(whale_rhi_vulkan PRIVATE /W4 /permissive- /Zc:__cplusplus /utf-8)
else()
    target_compile_options(whale_rhi_vulkan PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
endif() # WHALE_BUILD_GRAPHICS - the Vulkan backend needs Vulkan + SDL3

# The convenience target: everything a consumer that needs a device links.
#
# WHOLE_ARCHIVE is required, not cosmetic: a static archive only contributes the
# objects that resolve some symbol, and the backend's registration is a static
# initializer with no caller. Without this the backend builds, links, and is
# silently absent at runtime - which is exactly what happened on the first run
# of this seam (the sample logged "no registered backend" with the library on
# the link line).
add_library(whale_rhi_backend INTERFACE)
# WHOLE_ARCHIVE is required, not cosmetic: a static archive only contributes the
# objects that resolve some symbol, and the backend's registration is a static
# initializer with no caller. Without this the backend builds, links, and is
# silently absent at runtime - which is exactly what happened on the first run
# of this seam (the sample logged "no registered backend" with the library on
# the link line). The LINK_LIBRARY expression lives in the interface's link
# libraries, because an INTERFACE target cannot carry link options.
# Tell a consumer that a real backend is attached, so a headless test can
# assert the wiring instead of assuming it.
if(WHALE_BUILD_GRAPHICS)
target_compile_definitions(whale_rhi_backend INTERFACE WHALE_TESTS_LINK_VULKAN_BACKEND=1)

target_link_libraries(whale_rhi_backend INTERFACE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,whale_rhi_vulkan>"
    whale_rhi
    whale_rhi_vulkan)
else()
target_link_libraries(whale_rhi_backend INTERFACE
    whale_rhi)
endif()
