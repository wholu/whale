#pragma once

// The GPU trace surface: the ray-tracing pipeline, the shader binding table and
// the layout rules that connect them.
//
// Behavior contract: docs/design/rhi-raytracing-pipeline-notes.md (Room A
// reference reading; two-room clean-room split). This header is the interface:
// it names no backend type, and every rule it states is checkable without a
// device, so a headless lane can prove the contract.
//
// What this header owns: the closed four-kind group enum, the two descriptors,
// the validation of both, and the two objects that answer layout questions.
// What it does not own: shader compilation, anything written into the table, or
// the native pipeline object - that is the backend's, created through the seam's
// factory pair (whale/rhi/BackendRegistry.h).

#include "whale/core/Config.h"
#include "whale/rhi/RayTracing.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace whale::rhi {

// --- the closed group kinds (invariant 6) ------------------------------------
// A general group (ray gen, miss, callable) and a hit group are the two shapes
// every backend needs, so the interface names the four kinds and nothing finer.
enum class RayTracingGroupKind : u8 { RayGen = 0, Miss = 1, HitGroup = 2, Callable = 3 };

inline constexpr u32 kRayTracingGroupKindCount = 4;

[[nodiscard]] inline const char* ray_tracing_group_kind_name(RayTracingGroupKind kind) {
    switch (kind) {
    case RayTracingGroupKind::RayGen:
        return "ray_gen";
    case RayTracingGroupKind::Miss:
        return "miss";
    case RayTracingGroupKind::HitGroup:
        return "hit_group";
    case RayTracingGroupKind::Callable:
        return "callable";
    }
    return "unknown";
}

// Caps so a descriptor cannot allocate unbounded (the spec's budget section).
inline constexpr u32 kMaxRayGenGroups = 8;
inline constexpr u32 kMaxMissGroups = 256;
inline constexpr u32 kMaxHitGroups = 65536;
inline constexpr u32 kMaxCallableGroups = 4096;
inline constexpr u32 kMaxLocalBindingBytes = 32 * 1024;
inline constexpr u32 kMaxRayTracingGroups =
    kMaxRayGenGroups + kMaxMissGroups + kMaxHitGroups + kMaxCallableGroups;

// --- the descriptors ---------------------------------------------------------

// One shader group. `max_payload_bytes` and `max_attribute_bytes` are validated
// against the pipeline's ceilings at creation, not at dispatch (invariant 5).
struct RayTracingGroupDesc {
    RayTracingGroupKind kind = RayTracingGroupKind::RayGen;
    const char* name = "";
    u32 max_payload_bytes = 0;
    u32 max_attribute_bytes = 0;
    // A ray query inclusion mask; must be a subset of the masks the trace uses.
    u32 visibility_mask = 0xFFu;
    // Hit-group composition: one closest-hit, with any-hit and the intersection
    // shader optional. Ignored for the other kinds.
    bool has_any_hit = false;
    bool has_intersection = false;
};

// The pipeline descriptor. `groups` order defines the group indices a trace
// names; `handle_size` and `group_alignment` come from the device's
// RayTracingSupport and are never assumed here (invariant 7).
struct RayTracingPipelineDesc {
    std::vector<RayTracingGroupDesc> groups{};
    u32 max_payload_bytes = 0;   // required, no default
    u32 max_attribute_bytes = 0; // required, no default
    u32 handle_size = 0;         // from the device
    u32 group_alignment = 0;     // from the device
    // A partial pipeline may be built for background compilation but is refused
    // at bind time, so the object reports `complete()` and a trace checks it.
    bool partial = false;
};

// The table descriptor: explicit slot counts per region, a record stride and the
// local binding bytes one record carries. Nothing is derived from geometry.
struct ShaderBindingTableDesc {
    u32 ray_gen_slots = 1;
    u32 miss_slots = 0;
    u32 hit_group_slots = 0;
    u32 callable_slots = 0;
    // 0 means one record per region: slot 0 is writable, any other slot is a loud
    // failure (invariant 8).
    u32 record_stride = 0;
    u32 local_binding_bytes = 0;
};

// --- the validation entry points ---------------------------------------------

// Validates a pipeline descriptor. Returns false and fills `reason` on the first
// rule it breaks; a caller may pass nullptr for `reason` to skip the text.
[[nodiscard]] bool validate_ray_tracing_pipeline_desc(const RayTracingPipelineDesc& desc,
                                                      std::string* reason);

// Validates a table descriptor against its own caps (the pipeline's group counts
// are checked by the table object, which knows the pipeline).
[[nodiscard]] bool validate_shader_binding_table_desc(const ShaderBindingTableDesc& desc,
                                                      std::string* reason);

// --- the objects --------------------------------------------------------------

// A validated pipeline: the group tables, and the layout answers every table and
// every trace needs. The native pipeline lives in the backend; this object is the
// interface's half of it.
class RayTracingPipeline {
public:
    RayTracingPipeline() = default;
    ~RayTracingPipeline() = default;

    RayTracingPipeline(const RayTracingPipeline&) = default;
    RayTracingPipeline& operator=(const RayTracingPipeline&) = default;
    RayTracingPipeline(RayTracingPipeline&&) = default;
    RayTracingPipeline& operator=(RayTracingPipeline&&) = default;

    // Builds from a descriptor. Returns false - after filling `reason` - when the
    // descriptor breaks any rule, so a caller never holds a half-valid pipeline.
    [[nodiscard]] bool create(const RayTracingPipelineDesc& desc, std::string* reason);

    // The device-reported sizes this pipeline was built with.
    [[nodiscard]] u32 handle_size() const { return handle_size_; }
    [[nodiscard]] u32 group_alignment() const { return group_alignment_; }
    [[nodiscard]] u32 max_payload_bytes() const { return max_payload_bytes_; }
    [[nodiscard]] u32 max_attribute_bytes() const { return max_attribute_bytes_; }

    // How many groups of each kind, and the total.
    [[nodiscard]] u32 group_count(RayTracingGroupKind kind) const;
    [[nodiscard]] u32 group_count() const { return group_total_; }
    // The index a trace names: the kind of one group, checked.
    [[nodiscard]] bool group_index(u32 index, RayTracingGroupKind& out_kind) const;

    // One table record: the handle bytes rounded up to the group alignment, plus
    // the local binding bytes. Published, never recomputed by a consumer.
    [[nodiscard]] u32 record_size(u32 local_binding_bytes = 0) const;

    // A partial pipeline cannot be traced (invariant 10's other half).
    [[nodiscard]] bool complete() const { return !partial_; }
    [[nodiscard]] bool valid() const { return valid_; }

private:
    std::vector<RayTracingGroupDesc> groups_{};
    u32 counts_[kRayTracingGroupKindCount] = {0, 0, 0, 0};
    u32 group_total_ = 0;
    u32 handle_size_ = 0;
    u32 group_alignment_ = 0;
    u32 max_payload_bytes_ = 0;
    u32 max_attribute_bytes_ = 0;
    bool partial_ = false;
    bool valid_ = false;
};

// A table built against one pipeline. It answers the four regions' layout and
// guards the stride rule, so a slot write can never run off a fixed buffer.
class ShaderBindingTable {
public:
    ShaderBindingTable() = default;
    ~ShaderBindingTable() = default;

    ShaderBindingTable(const ShaderBindingTable&) = default;
    ShaderBindingTable& operator=(const ShaderBindingTable&) = default;
    ShaderBindingTable(ShaderBindingTable&&) = default;
    ShaderBindingTable& operator=(ShaderBindingTable&&) = default;

    // Builds against `pipeline`. The table's slot counts must fit the pipeline's
    // group counts, and its stride rule must hold.
    [[nodiscard]] bool create(const RayTracingPipeline& pipeline,
                              const ShaderBindingTableDesc& desc, std::string* reason);

    // The region layout: the byte offset, the record stride and the byte size of
    // one kind's records. A zero-stride region reports one record.
    [[nodiscard]] u32 region_offset(RayTracingGroupKind kind) const;
    [[nodiscard]] u32 region_stride(RayTracingGroupKind kind) const;
    [[nodiscard]] u32 region_size(RayTracingGroupKind kind) const;
    [[nodiscard]] u32 slot_count(RayTracingGroupKind kind) const;

    // The byte offset one (kind, slot) record starts at. Returns false - after
    // filling `reason` - when the slot is out of range or the region has no stride
    // (invariant 8: zero stride means one record, not indexable).
    [[nodiscard]] bool slot_offset(RayTracingGroupKind kind, u32 slot, u32& out_offset,
                                   std::string* reason) const;

    // Total bytes the four regions occupy.
    [[nodiscard]] u32 total_bytes() const { return total_bytes_; }
    [[nodiscard]] bool valid() const { return valid_; }

private:
    u32 slots_[kRayTracingGroupKindCount] = {0, 0, 0, 0};
    u32 offsets_[kRayTracingGroupKindCount] = {0, 0, 0, 0};
    // The distance between consecutive records *in this table's layout*: the requested
    // stride when one was given, the record size otherwise. `offsets_`, `region_size()`
    // and `slot_offset()` all advance by it so the layout a writer sees and the stride a
    // dispatch reads with are the same number.
    u32 layout_stride_ = 0;
    u32 stride_ = 0;
    u32 local_binding_bytes_ = 0;
    u32 record_size_ = 0;
    u32 total_bytes_ = 0;
    bool valid_ = false;
};

// --- the trace command's descriptor ------------------------------------------

// What a trace names: one pipeline, one ray-gen group, this table, and the three
// dimensions. `validate_trace` is the guard every backend calls first, so a
// zero dimension or an incomplete pipeline is refused before recording.
struct RayTraceDispatch {
    const RayTracingPipeline* pipeline = nullptr;
    const ShaderBindingTable* table = nullptr;
    u32 ray_gen_index = 0;
    u32 width = 0;
    u32 height = 0;
    u32 depth = 1;
};

[[nodiscard]] bool validate_trace(const RayTraceDispatch& dispatch, std::string* reason);

} // namespace whale::rhi
