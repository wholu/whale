#pragma once

// Ray-tracing resources (R-T1).
//
// The surface is deliberately small: a bottom-level structure (BLAS) owns indexed triangle
// geometry, a top-level structure (TLAS) owns instance records, and both are built through
// Device::build_acceleration_structure(). Nothing here is required for the raster path; every
// entry point validates the device capability and returns nullptr/false when
// VK_KHR_acceleration_structure or VK_KHR_ray_query is absent.
//
// Coordinate convention: instance transforms are our usual column-major local-to-world Mat4.
// The Vulkan backend converts to the native row-major 3x4 record, so callers never see a
// transposed or transposed-twice matrix.

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/rhi/Resources.h"

#include <memory>
#include <span>

namespace whale::rhi {

class Buffer;

enum class AccelerationStructureKind : u8 {
    BottomLevel,
    TopLevel,
};

// Mirrors the useful subset of VkBuildAccelerationStructureFlagBitsKHR. Values are our own
// bit assignments; the backend translates them.
enum class AccelerationStructureFlag : u32 {
    None = 0,
    AllowUpdate = 1u << 0,
    PreferFastBuild = 1u << 1,
    PreferFastTrace = 1u << 2,
    AllowCompaction = 1u << 3,
};

[[nodiscard]] constexpr AccelerationStructureFlag operator|(AccelerationStructureFlag a,
                                                            AccelerationStructureFlag b) {
    return static_cast<AccelerationStructureFlag>(static_cast<u32>(a) | static_cast<u32>(b));
}

[[nodiscard]] constexpr bool has_flag(AccelerationStructureFlag value,
                                      AccelerationStructureFlag bit) {
    return (static_cast<u32>(value) & static_cast<u32>(bit)) != 0;
}

// One indexed triangle geometry inside a bottom-level structure. Vertex and index buffers must
// have been created with BufferUsage::AccelerationGeometry; the offsets are byte offsets.
struct AccelerationGeometry {
    const Buffer* vertex_buffer = nullptr;
    u64 vertex_offset = 0;
    u32 vertex_count = 0;
    u32 vertex_stride = 0; // bytes per vertex, usually sizeof(MeshVertex)
    const Buffer* index_buffer = nullptr;
    u64 index_offset = 0;
    u32 index_count = 0;
    bool indices_are_32_bit = true;
    // Opaque geometry can skip any-hit shaders; our path has no shaders, and the flag documents
    // the intent for a later material path.
    bool opaque = true;
};

struct AccelerationStructureDesc {
    AccelerationStructureKind kind = AccelerationStructureKind::BottomLevel;
    // BLAS geometry. Ignored for a TLAS.
    std::span<const AccelerationGeometry> geometries{};
    // TLAS capacity. Must be at least 1 for a top-level structure.
    u32 max_instances = 0;
    AccelerationStructureFlag flags =
        AccelerationStructureFlag::PreferFastTrace | AccelerationStructureFlag::AllowUpdate;
    const char* name = "acceleration structure";
};

// One TLAS instance. `source` must outlive the build and every ray query that uses it.
struct AccelerationInstance {
    Mat4 transform = Mat4::identity(); // local to world (column-major)
    const AccelerationStructure* source = nullptr; // must be a built BLAS
    u32 instance_id = 0;
    // Ray query inclusion mask. 0 means the instance is invisible to every query.
    u32 visibility_mask = 0xFFu;
    u32 hit_group_offset = 0;
    bool force_opaque = true;
    bool disable_triangle_culling = false;
    bool flip_triangle_winding = false;
};

// BLAS or TLAS. Created and destroyed by Device. The native handle is a
// VkAccelerationStructureKHR and is only exposed for the ray-query descriptor writer.
class AccelerationStructure {
public:
    AccelerationStructure();
    ~AccelerationStructure();

    AccelerationStructure(const AccelerationStructure&) = delete;
    AccelerationStructure& operator=(const AccelerationStructure&) = delete;
    AccelerationStructure(AccelerationStructure&&) = delete;
    AccelerationStructure& operator=(AccelerationStructure&&) = delete;

    [[nodiscard]] AccelerationStructureKind kind() const;
    // Device memory owned by the structure (VkAccelerationStructureBuildSizesInfoKHR::
    // accelerationStructureSize). Zero when creation failed or the device has no ray tracing.
    [[nodiscard]] u64 memory_size() const;
    // Scratch bytes the next build needs. Zero before the first successful build query.
    [[nodiscard]] u64 scratch_size() const;
    // Instance capacity for a TLAS, geometry count for a BLAS.
    [[nodiscard]] u32 element_capacity() const;
    [[nodiscard]] bool built() const;
    // VkAccelerationStructureKHR, or nullptr. Only valid until the owning Device is destroyed.
    [[nodiscard]] void* native_handle() const;

    struct Impl;

private:
    friend class Device;
    friend class DescriptorSet;
    std::unique_ptr<Impl> impl_;
};

// Renderer-facing feature summary. `build` covers BLAS/TLAS creation and building; `query`
// covers GLSL rayQueryEXT in compute shaders. Both are false on Intel UHD (Vulkan 1.3, no
// VK_KHR_ray_query), which keeps the raster fallback the only path there.
struct RayTracingSupport {
    bool build = false;
    bool query = false;
    u32 max_instances = 0;
    u32 scratch_alignment = 0;
    // Empty when build && query; otherwise a short human-readable reason.
    const char* reason = "ray tracing unavailable";
};

} // namespace whale::rhi
