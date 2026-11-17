// The GPU trace surface's interface half: descriptor validation and the layout
// answers, both device-independent.
//
// Contract: docs/design/rhi-raytracing-pipeline-notes.md (Room A). Every rule
// below is checkable without a device, so the lane's headless tests prove the
// contract and the backends only fill the native objects.

#include "whale/rhi/RayTracingPipeline.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cstdio>

namespace whale::rhi {

namespace {

[[nodiscard]] u32 round_up(u32 value, u32 alignment) {
    if (alignment <= 1u) {
        return value;
    }
    const u32 remainder = value % alignment;
    return remainder == 0u ? value : value + (alignment - remainder);
}

[[nodiscard]] u32 group_cap(RayTracingGroupKind kind) {
    switch (kind) {
    case RayTracingGroupKind::RayGen:
        return kMaxRayGenGroups;
    case RayTracingGroupKind::Miss:
        return kMaxMissGroups;
    case RayTracingGroupKind::HitGroup:
        return kMaxHitGroups;
    case RayTracingGroupKind::Callable:
        return kMaxCallableGroups;
    }
    return 0;
}

void set_reason(std::string* reason, const char* text) {
    if (reason != nullptr) {
        *reason = text;
    }
}

} // namespace

bool validate_ray_tracing_pipeline_desc(const RayTracingPipelineDesc& desc, std::string* reason) {
    // 1. Zero shader groups is refused loudly (invariant 2).
    if (desc.groups.empty()) {
        set_reason(reason, "a ray-tracing pipeline needs at least one shader group");
        return false;
    }
    if (desc.groups.size() > kMaxRayTracingGroups) {
        set_reason(reason, "a ray-tracing pipeline declares more groups than the budget allows");
        return false;
    }

    // 2. Ray-gen is the only required kind (invariant 3): one ray-gen alone is
    //    legal, zero ray-gen is not, and the rest may be empty.
    u32 counts[kRayTracingGroupKindCount] = {0, 0, 0, 0};
    for (const RayTracingGroupDesc& group : desc.groups) {
        const u32 kind = static_cast<u32>(group.kind);
        if (kind >= kRayTracingGroupKindCount) {
            set_reason(reason, "a shader group uses a kind outside the closed enum");
            return false;
        }
        ++counts[kind];
    }
    if (counts[static_cast<u32>(RayTracingGroupKind::RayGen)] == 0u) {
        set_reason(reason, "a ray-tracing pipeline needs at least one ray-gen group");
        return false;
    }
    for (u32 kind = 0; kind < kRayTracingGroupKindCount; ++kind) {
        if (counts[kind] > group_cap(static_cast<RayTracingGroupKind>(kind))) {
            set_reason(reason, "a ray-tracing pipeline exceeds one group kind's budget");
            return false;
        }
    }

    // 3. No group entry may be null: a null name is a descriptor error, not a
    //    skipped slot (invariant 4).
    for (const RayTracingGroupDesc& group : desc.groups) {
        if (group.name == nullptr || group.name[0] == '\0') {
            set_reason(reason, "a shader group has no name");
            return false;
        }
    }

    // 4. Budgets are checked at creation (invariant 5): the required ceilings and
    //    the per-group payload/attribute sizes.
    if (desc.max_payload_bytes == 0u) {
        set_reason(reason, "a ray-tracing pipeline needs a non-zero max payload size");
        return false;
    }
    if (desc.max_attribute_bytes == 0u) {
        set_reason(reason, "a ray-tracing pipeline needs a non-zero max attribute size");
        return false;
    }
    for (const RayTracingGroupDesc& group : desc.groups) {
        if (group.max_payload_bytes > desc.max_payload_bytes) {
            set_reason(reason, "a shader group's payload size exceeds the pipeline's ceiling");
            return false;
        }
        if (group.max_attribute_bytes > desc.max_attribute_bytes) {
            set_reason(reason, "a shader group's attribute size exceeds the pipeline's ceiling");
            return false;
        }
        if (group.has_any_hit && group.kind != RayTracingGroupKind::HitGroup) {
            set_reason(reason, "only a hit group may declare an any-hit stage");
            return false;
        }
        if (group.has_intersection && group.kind != RayTracingGroupKind::HitGroup) {
            set_reason(reason, "only a hit group may declare an intersection stage");
            return false;
        }
    }

    // 5. The device-reported sizes are required (invariant 7): a pipeline cannot
    //    publish a handle size it was not given.
    if (desc.handle_size == 0u) {
        set_reason(reason, "a ray-tracing pipeline needs the device's shader handle size");
        return false;
    }
    if (desc.group_alignment == 0u) {
        set_reason(reason, "a ray-tracing pipeline needs the device's group alignment");
        return false;
    }
    return true;
}

bool validate_shader_binding_table_desc(const ShaderBindingTableDesc& desc, std::string* reason) {
    if (desc.ray_gen_slots == 0u) {
        set_reason(reason, "a shader binding table needs at least one ray-gen slot");
        return false;
    }
    if (desc.ray_gen_slots > kMaxRayGenGroups || desc.miss_slots > kMaxMissGroups ||
        desc.hit_group_slots > kMaxHitGroups || desc.callable_slots > kMaxCallableGroups) {
        set_reason(reason, "a shader binding table exceeds one region's budget");
        return false;
    }
    if (desc.local_binding_bytes > kMaxLocalBindingBytes) {
        set_reason(reason, "a shader binding table exceeds the local binding data budget");
        return false;
    }
    return true;
}

bool RayTracingPipeline::create(const RayTracingPipelineDesc& desc, std::string* reason) {
    valid_ = false;
    if (!validate_ray_tracing_pipeline_desc(desc, reason)) {
        return false;
    }

    groups_ = desc.groups;
    for (u32 kind = 0; kind < kRayTracingGroupKindCount; ++kind) {
        counts_[kind] = 0;
    }
    group_total_ = 0;
    for (const RayTracingGroupDesc& group : groups_) {
        ++counts_[static_cast<u32>(group.kind)];
        ++group_total_;
    }
    handle_size_ = desc.handle_size;
    group_alignment_ = desc.group_alignment;
    max_payload_bytes_ = desc.max_payload_bytes;
    max_attribute_bytes_ = desc.max_attribute_bytes;
    partial_ = desc.partial;
    valid_ = true;
    return true;
}

u32 RayTracingPipeline::group_count(RayTracingGroupKind kind) const {
    const u32 index = static_cast<u32>(kind);
    return index < kRayTracingGroupKindCount ? counts_[index] : 0u;
}

bool RayTracingPipeline::group_index(u32 index, RayTracingGroupKind& out_kind) const {
    if (!valid_ || index >= group_total_) {
        return false;
    }
    out_kind = groups_[static_cast<std::size_t>(index)].kind;
    return true;
}

u32 RayTracingPipeline::record_size(u32 local_binding_bytes) const {
    if (!valid_) {
        return 0;
    }
    return round_up(handle_size_, group_alignment_) + local_binding_bytes;
}

bool ShaderBindingTable::create(const RayTracingPipeline& pipeline,
                                const ShaderBindingTableDesc& desc, std::string* reason) {
    valid_ = false;
    if (!pipeline.valid()) {
        set_reason(reason, "a shader binding table needs a valid pipeline");
        return false;
    }
    if (!validate_shader_binding_table_desc(desc, reason)) {
        return false;
    }

    const u32 wanted[kRayTracingGroupKindCount] = {
        desc.ray_gen_slots, desc.miss_slots, desc.hit_group_slots, desc.callable_slots};
    const RayTracingGroupKind kinds[kRayTracingGroupKindCount] = {
        RayTracingGroupKind::RayGen, RayTracingGroupKind::Miss, RayTracingGroupKind::HitGroup,
        RayTracingGroupKind::Callable};

    // The table's slot counts must fit the pipeline's group counts, so SBT slot
    // counts cannot drift from the pipeline (invariant 4's other half).
    for (u32 kind = 0; kind < kRayTracingGroupKindCount; ++kind) {
        if (wanted[kind] > pipeline.group_count(kinds[kind])) {
            set_reason(reason, "a shader binding table declares more slots than its pipeline has "
                               "groups of that kind");
            return false;
        }
    }

    record_size_ = pipeline.record_size(desc.local_binding_bytes);
    // A stride below one record would make consecutive records overlap in the layout
    // below, so every slot after the first would read its neighbour's bytes.
    if (desc.record_stride != 0u && desc.record_stride < record_size_) {
        set_reason(reason, "a shader binding table's record stride is smaller than one full record");
        return false;
    }
    stride_ = desc.record_stride;
    local_binding_bytes_ = desc.local_binding_bytes;

    // The regions are laid out in creation order and are spaced by the same stride a
    // dispatch reads with: `region_stride()` is the caller's stride, so `region_offset()`
    // and `slot_offset()` must advance by it rather than by the tightly packed record
    // size. The two only agreed when a caller passed `record_stride == record_size()`,
    // which made every padded stride (the normal reason to have one: aligning each region
    // base to the device's group base alignment) publish bases that the dispatch then
    // stepped over, and a `total_bytes()` smaller than the span it actually covers.
    // Zero keeps the documented one-record-per-region rule (invariant 8) and packs at the
    // record size, which is the only stride a zero-stride region can use.
    layout_stride_ = stride_ != 0u ? stride_ : record_size_;
    u32 offset = 0;
    for (u32 kind = 0; kind < kRayTracingGroupKindCount; ++kind) {
        slots_[kind] = wanted[kind];
        offsets_[kind] = offset;
        offset += wanted[kind] * layout_stride_;
    }
    total_bytes_ = offset;
    valid_ = true;
    return true;
}

u32 ShaderBindingTable::region_offset(RayTracingGroupKind kind) const {
    const u32 index = static_cast<u32>(kind);
    return valid_ && index < kRayTracingGroupKindCount ? offsets_[index] : 0u;
}

u32 ShaderBindingTable::region_stride(RayTracingGroupKind kind) const {
    const u32 index = static_cast<u32>(kind);
    return valid_ && index < kRayTracingGroupKindCount && slots_[index] > 0u ? stride_ : 0u;
}

u32 ShaderBindingTable::region_size(RayTracingGroupKind kind) const {
    const u32 index = static_cast<u32>(kind);
    return valid_ && index < kRayTracingGroupKindCount ? slots_[index] * layout_stride_ : 0u;
}

u32 ShaderBindingTable::slot_count(RayTracingGroupKind kind) const {
    const u32 index = static_cast<u32>(kind);
    return valid_ && index < kRayTracingGroupKindCount ? slots_[index] : 0u;
}

bool ShaderBindingTable::slot_offset(RayTracingGroupKind kind, u32 slot, u32& out_offset,
                                     std::string* reason) const {
    if (!valid_) {
        set_reason(reason, "a shader binding table slot needs a valid table");
        return false;
    }
    const u32 index = static_cast<u32>(kind);
    if (index >= kRayTracingGroupKindCount) {
        set_reason(reason, "a shader binding table slot uses a kind outside the closed enum");
        return false;
    }
    if (slot >= slots_[index]) {
        set_reason(reason, "a shader binding table slot is outside its region");
        return false;
    }
    if (slot > 0u && stride_ == 0u) {
        // The zero-stride rule (invariant 8): slot 0 is always writable, any other
        // slot needs a stride, because a fixed buffer would be overrun.
        set_reason(reason, "a zero-stride region holds one record; slot 0 only");
        return false;
    }
    out_offset = offsets_[index] + slot * layout_stride_;
    return true;
}

bool validate_trace(const RayTraceDispatch& dispatch, std::string* reason) {
    // trace_rays requires positive dimensions (invariant 9).
    if (dispatch.width == 0u || dispatch.height == 0u || dispatch.depth == 0u) {
        set_reason(reason, "a trace needs positive width, height and depth");
        return false;
    }
    if (dispatch.pipeline == nullptr || dispatch.table == nullptr) {
        set_reason(reason, "a trace needs its own pipeline and shader binding table");
        return false;
    }
    if (!dispatch.pipeline->valid() || !dispatch.table->valid()) {
        set_reason(reason, "a trace needs a complete pipeline and a valid shader binding table");
        return false;
    }
    // A partial pipeline is refused at bind, not at dispatch (invariant 10).
    if (!dispatch.pipeline->complete()) {
        set_reason(reason, "a partial pipeline cannot be traced");
        return false;
    }
    // One ray-gen group is named per trace, and the pipeline must have it.
    RayTracingGroupKind kind = RayTracingGroupKind::RayGen;
    if (!dispatch.pipeline->group_index(dispatch.ray_gen_index, kind) ||
        kind != RayTracingGroupKind::RayGen) {
        set_reason(reason, "a trace must name one of the pipeline's ray-gen groups");
        return false;
    }
    return true;
}

} // namespace whale::rhi
