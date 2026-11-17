// Device's lifecycle, on the interface side of the seam.
//
// This file owns the only dispatch point: create() asks the registry which
// backend answers, calls that backend's factory, and stores the opaque object;
// destroy() hands it back through the same entry. Nothing here names a
// backend-specific type - the concrete Device::Impl lives in the backend
// library (engine/rhi/src/VulkanDevice.cpp and friends).
//
// Contract: docs/design/rhi-multibackend-notes.md (Room A).

#include "whale/rhi/Device.h"

#include "whale/core/Log.h"

#include <utility>

namespace whale::rhi {

Device::Device() = default;

Device::~Device() {
    destroy();
}

bool Device::create(const DeviceDesc& desc) {
    destroy();

    // The one dispatch point.
    const BackendEntry* backend = select_backend(desc.preferred_backend, desc.feature_level);
    if (backend == nullptr || backend->create == nullptr) {
        // Loud failure, never a silent stub: an inert backend is a real
        // backend that answers support and then cannot build a device.
        WHALE_LOG_ERROR("rhi", "no usable RHI backend for feature level {} ({} registered)",
                      desc.feature_level, registered_backend_count());
        return false;
    }

    void* object = backend->create(desc);
    if (object == nullptr) {
        WHALE_LOG_ERROR("rhi", "backend {} could not create a device", backend->name);
        return false;
    }

    impl_ = static_cast<Impl*>(object);
    active_backend_ = backend;
    WHALE_LOG_INFO("rhi", "device created by backend {}", backend->name);
    return true;
}

void Device::destroy() {
    if (impl_ == nullptr) {
        return;
    }
    if (active_backend_ != nullptr && active_backend_->destroy != nullptr) {
        active_backend_->destroy(impl_);
    } else if (active_backend_ != nullptr) {
        // A backend without a destroy function is a broken registration; the
        // registry refuses those at register time, so this is defensive.
        WHALE_LOG_ERROR("rhi", "backend {} has no destroy for its device object",
                      active_backend_->name);
    }
    impl_ = nullptr;
    active_backend_ = nullptr;
}

} // namespace whale::rhi
