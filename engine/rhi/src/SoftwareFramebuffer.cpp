// The interface side of the software surface: ask the registry which backend
// answers, take that backend's table, and refuse an incomplete one loudly.
//
// Contract: docs/design/rhi-multibackend-notes.md (Room A). The surface is the
// contract, so this file names no backend and holds no rasterizer.

#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/SoftwareFramebuffer.h"

#include "whale/core/Log.h"

namespace whale::rhi::software {

bool acquire_software_framebuffer(const FrameDesc& desc, Api* out_api, ObjectHandle* out_object) {
    if (out_api == nullptr || out_object == nullptr) {
        WHALE_LOG_ERROR("rhi", "software surface: acquire needs a table and an object slot");
        return false;
    }
    if (desc.width == 0 || desc.height == 0) {
        WHALE_LOG_ERROR("rhi", "software surface: a framebuffer needs a non-zero extent");
        return false;
    }
    *out_object = nullptr;

    // The one dispatch point: the same selection the rest of the engine uses.
    const BackendEntry* backend = select_backend(BackendId::Software, kMaxFeatureLevel);
    if (backend == nullptr || backend->create_software_surface == nullptr) {
        WHALE_LOG_ERROR("rhi", "software surface: no registered backend offers one ({} registered)",
                      registered_backend_count());
        return false;
    }

    Api api{};
    void* object = nullptr;
    if (!backend->create_software_surface(desc, &api, &object) || object == nullptr) {
        WHALE_LOG_ERROR("rhi", "software surface: backend {} could not create a framebuffer",
                      backend->name);
        return false;
    }

    // An incomplete table is a broken backend, not a usable one.
    const bool complete = api.begin != nullptr && api.clear != nullptr &&
                          api.draw_triangle != nullptr && api.read_pixels != nullptr &&
                          api.width != nullptr && api.height != nullptr && api.destroy != nullptr;
    if (!complete || api.version != kApiVersion) {
        WHALE_LOG_ERROR("rhi", "software surface: backend {} handed back an incomplete table (version {})",
                      backend->name, api.version);
        if (api.destroy != nullptr && object != nullptr) {
            api.destroy(object);
        }
        return false;
    }

    *out_api = api;
    *out_object = object;
    WHALE_LOG_INFO("rhi", "software surface: {}x{} framebuffer from backend {}", desc.width,
                 desc.height, backend->name);
    return true;
}

} // namespace whale::rhi::software

namespace whale::rhi {

bool backend_offers_software_surface(BackendId id) {
    const BackendEntry* backend = find_backend(id);
    return backend != nullptr && backend->create_software_surface != nullptr;
}

bool backend_offers_ray_tracing(BackendId id) {
    const BackendEntry* backend = find_backend(id);
    return backend != nullptr && backend->create_ray_tracing_pipeline != nullptr;
}

} // namespace whale::rhi
