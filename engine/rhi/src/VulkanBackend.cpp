// The Vulkan backend's registration: the pair of functions the seam requires,
// and the single line that puts them in the registry.
//
// Contract: docs/design/rhi-multibackend-notes.md (Room A). A backend's whole
// contribution to the interface is `is_supported` + `create` (+ `destroy` when
// it owns heap), registered once, in its own file: adding a second backend
// edits that backend's file and nothing on the interface side.

#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/Device.h"

#include "whale/core/Log.h"

namespace whale::rhi {

// The backend's entry points, defined in VulkanDevice.cpp.
void* vulkan_create_device(const DeviceDesc& desc);
void vulkan_destroy_device(void* object);

namespace {

// The feature level this backend can honour. It is a capability contract, not
// an API version: a level is answered by capability, and the level above it is
// refused loudly rather than partially implemented.
bool vulkan_is_supported(u32 feature_level) {
    return feature_level >= kMinFeatureLevel && feature_level <= kMaxFeatureLevel;
}

void* vulkan_create(const DeviceDesc& desc) {
    return vulkan_create_device(desc);
}

void vulkan_destroy(void* object) {
    vulkan_destroy_device(object);
}

// One registration, in this backend's own file.
bool register_vulkan_backend() {
    BackendEntry entry{};
    entry.id = BackendId::Vulkan;
    entry.name = "vulkan";
    entry.is_supported = vulkan_is_supported;
    entry.create = vulkan_create;
    entry.destroy = vulkan_destroy;
    return register_backend(entry);
}

// Linking this library is the registration: a static initializer runs before
// any renderer code asks the registry which backend answers. The result is
// kept so a failure is visible in the log at startup rather than as a missing
// backend later.
const bool g_vulkan_registered = register_vulkan_backend();

} // namespace

// Exposed so a test can ask whether the registration landed.
[[nodiscard]] bool vulkan_backend_registered() {
    return g_vulkan_registered;
}

} // namespace whale::rhi
