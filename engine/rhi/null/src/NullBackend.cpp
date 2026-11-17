// The null backend's registration.
//
// It answers `is_supported` for the lower feature levels and hands back no
// device object, so `Device::create()` fails loudly with the backend named in
// the log - which is the whole point: the renderer's startup path is exercised
// on a machine with no GPU, and the failure looks exactly like a backend that
// could not initialize, not like a missing code path.
#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/Device.h"

#include "whale/core/Log.h"
#include "whale/rhi/null/NullBackend.h"

namespace whale::rhi {

namespace {

bool null_is_supported(u32 feature_level) {
    return feature_level >= kMinFeatureLevel && feature_level <= kNullBackendMaxFeatureLevel;
}

void* null_create(const DeviceDesc& desc) {
    // A real refusal, logged with the request that produced it: this is the
    // loud-failure path the contract requires of an entry point that cannot
    // honour its contract, never a silent no-op.
    const char* application = desc.application_name != nullptr ? desc.application_name : "";
    WHALE_LOG_ERROR("rhi", "null backend: no device object for feature level {} from a {}x{} "
                         "request (app: {})",
                  desc.feature_level, desc.width, desc.height, application);
    return nullptr;
}

void null_destroy(void* object) {
    // No object is ever handed out, so there is nothing to free; a non-null
    // pointer here would mean the engine called a destroy without a create.
    (void)object;
}

bool register_null_backend() {
    BackendEntry entry{};
    entry.id = BackendId::Null;
    entry.name = "null";
    entry.is_supported = null_is_supported;
    entry.create = null_create;
    entry.destroy = null_destroy;
    return register_backend(entry);
}

} // namespace

// Linking this library is the registration. `static` keeps the flag internal to
// this translation unit while letting null_backend_linked() report it.
static const bool g_null_registered = register_null_backend();

bool null_backend_linked() {
    return g_null_registered;
}

} // namespace whale::rhi
