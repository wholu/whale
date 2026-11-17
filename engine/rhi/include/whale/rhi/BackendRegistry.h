#pragma once

// The RHI backend seam: the registry every backend registers with, and the one
// dispatch point the renderer uses to pick which backend answers.
//
// Behavior contract: docs/design/rhi-multibackend-notes.md (Room A reference
// reading; two-room clean-room split). This header is the *interface*: it names
// no backend-specific type, and no public signature may acquire one.
//
// The seam in one paragraph: a backend is a pair of functions ("can you run at
// this feature level?" and "hand back your device object"), registered once by
// the library that implements it. `select_backend()` is the only place the
// engine asks which backend answers, and `active_backend()` is the only place
// it asks which one did.

#include "whale/core/Config.h"
#include "whale/rhi/RayTracingPipeline.h"
#include "whale/rhi/SoftwareFramebuffer.h"

#include <cstdint>

namespace whale::rhi {

// Backend identity is a closed enum living in the interface, so nothing above
// the seam may branch on a backend type.
//
// `Stub` is reserved for tests that need to register a backend without
// colliding with a real one; it is never selected by the engine.
enum class BackendId : u8 { None = 0, Null = 1, Vulkan = 2, Stub = 3, Software = 4 };

// Feature levels are a capability contract, not a mirror of any one API.
inline constexpr u32 kMinFeatureLevel = 1;
inline constexpr u32 kMaxFeatureLevel = 5;

// True when the backend with this id offers the headless software framebuffer
// surface (SoftwareFramebuffer.h). A backend that cannot render without a
// device answers false, which is a legitimate answer.
[[nodiscard]] bool backend_offers_software_surface(BackendId id);

// True when the backend with this id offers the GPU trace surface (a ray-tracing
// pipeline and a shader binding table). A backend that cannot trace answers
// false, which is a legitimate answer.
[[nodiscard]] bool backend_offers_ray_tracing(BackendId id);

// A backend's whole contract is these two functions; the object they hand back
// is opaque to this header (it is the backend's own Device::Impl).
struct BackendEntry {
    BackendId id = BackendId::None;
    const char* name = "none";
    bool (*is_supported)(u32 feature_level) = nullptr;
    void* (*create)(const struct DeviceDesc& desc) = nullptr;
    void (*destroy)(void* object) = nullptr;

    // The headless software framebuffer surface. Present only on backends that
    // offer one; a null entry means "this backend cannot render without a
    // device", which is a legitimate answer - the Vulkan backend has none.
    bool (*create_software_surface)(const struct whale::rhi::software::FrameDesc& desc,
                                    struct whale::rhi::software::Api* api,
                                    void** object) = nullptr;
    // The GPU trace surface: a ray-tracing pipeline and a shader binding table.
    // Present only on backends that can trace; the interface half (validation and
    // layout) lives in whale_rhi, so a null entry is a refusal, never a silent no-op.
    bool (*create_ray_tracing_pipeline)(const struct whale::rhi::RayTracingPipelineDesc& desc,
                                        void** out_pipeline) = nullptr;
    bool (*create_shader_binding_table)(const whale::rhi::RayTracingPipeline& pipeline,
                                        const struct whale::rhi::ShaderBindingTableDesc& desc,
                                        void** out_table) = nullptr;
};

// Registers a backend. Returns false - after logging - for a null entry, a
// duplicate id or a duplicate name; the first registration of an id wins.
[[nodiscard]] bool register_backend(const BackendEntry& entry);

// The registered backends, in registration order.
[[nodiscard]] u32 registered_backend_count();
[[nodiscard]] const BackendEntry* backend_at(u32 index);
[[nodiscard]] const BackendEntry* find_backend(BackendId id);

// The one dispatch point: pick the backend for a preferred id (None = any) at
// a feature level. Returns nullptr only when no backend supports the level;
// that is a loud failure, never a silent fallback to "no device".
[[nodiscard]] const BackendEntry* select_backend(BackendId preferred, u32 feature_level);

// Which backend answered the last selection, and its name. A backend that has
// not been selected answers None/"none".
[[nodiscard]] BackendId active_backend();
[[nodiscard]] const char* active_backend_name();

// Drops one registration. Tests use it to clean up a stub backend they added,
// and a future backend-unload path would too; an unknown id is a no-op that
// returns false.
[[nodiscard]] bool unregister_backend(BackendId id);

// Restores the startup snapshot and clears the active selection. Tests use
// it; the engine never does.
void reset_backends_for_tests();

} // namespace whale::rhi
