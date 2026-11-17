// Tests for the GPU trace surface: one case per invariant of
// docs/design/rhi-raytracing-pipeline-notes.md that a headless lane can prove
// (the descriptor rules, the layout rules, the stride rule and the trace guard).

#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/RayTracingPipeline.h"

#include "test_framework.h"

#include <string>

namespace {

using namespace whale;
using namespace whale::rhi;

RayTracingGroupDesc group(RayTracingGroupKind kind, const char* name, u32 payload = 64u) {
    RayTracingGroupDesc desc;
    desc.kind = kind;
    desc.name = name;
    desc.max_payload_bytes = payload;
    desc.max_attribute_bytes = 8u;
    return desc;
}

// A one-ray-gen pipeline with the device-reported sizes filled in.
RayTracingPipelineDesc minimal_desc() {
    RayTracingPipelineDesc desc;
    desc.groups.push_back(group(RayTracingGroupKind::RayGen, "ray_gen"));
    desc.max_payload_bytes = 256u;
    desc.max_attribute_bytes = 16u;
    desc.handle_size = 32u;
    desc.group_alignment = 64u;
    return desc;
}

std::string failure(const RayTracingPipelineDesc& desc) {
    std::string reason;
    (void)validate_ray_tracing_pipeline_desc(desc, &reason);
    return reason;
}

} // namespace

TEST_CASE(rt_pipeline_refuses_zero_groups_loudly) {
    // Invariant 2: an empty group table is a descriptor error, not a silent
    // "no pipeline".
    RayTracingPipelineDesc desc = minimal_desc();
    desc.groups.clear();
    CHECK(!validate_ray_tracing_pipeline_desc(desc, nullptr));
    std::string reason;
    CHECK(!validate_ray_tracing_pipeline_desc(desc, &reason));
    CHECK(!reason.empty());
}

TEST_CASE(rt_pipeline_ray_gen_is_the_only_required_kind) {
    // Invariant 3: one ray-gen alone succeeds; zero ray-gen refuses; empty miss,
    // hit-group and callable is legal.
    RayTracingPipelineDesc only = minimal_desc();
    CHECK(validate_ray_tracing_pipeline_desc(only, nullptr));

    RayTracingPipelineDesc without = minimal_desc();
    without.groups[0].kind = RayTracingGroupKind::Miss;
    CHECK(!validate_ray_tracing_pipeline_desc(without, nullptr));
    CHECK(failure(without).find("ray-gen") != std::string::npos);

    RayTracingPipelineDesc full = minimal_desc();
    full.groups.push_back(group(RayTracingGroupKind::Miss, "miss"));
    full.groups.push_back(group(RayTracingGroupKind::HitGroup, "hit"));
    full.groups.push_back(group(RayTracingGroupKind::Callable, "callable"));
    CHECK(validate_ray_tracing_pipeline_desc(full, nullptr));
}

TEST_CASE(rt_pipeline_refuses_a_null_group_entry) {
    // Invariant 4: a null name is a descriptor error, so table slot counts cannot
    // drift from the pipeline's group counts.
    RayTracingPipelineDesc desc = minimal_desc();
    desc.groups[0].name = nullptr;
    CHECK(!validate_ray_tracing_pipeline_desc(desc, nullptr));
    desc.groups[0].name = "";
    CHECK(!validate_ray_tracing_pipeline_desc(desc, nullptr));
}

TEST_CASE(rt_pipeline_checks_budgets_at_creation_not_dispatch) {
    // Invariant 5: the ceilings are required and every group fits under them.
    RayTracingPipelineDesc desc = minimal_desc();
    desc.max_payload_bytes = 0;
    CHECK(!validate_ray_tracing_pipeline_desc(desc, nullptr));
    desc = minimal_desc();
    desc.max_attribute_bytes = 0;
    CHECK(!validate_ray_tracing_pipeline_desc(desc, nullptr));

    RayTracingPipelineDesc over = minimal_desc();
    over.groups[0].max_payload_bytes = over.max_payload_bytes + 1u;
    CHECK(!validate_ray_tracing_pipeline_desc(over, nullptr));
    over = minimal_desc();
    over.groups[0].max_attribute_bytes = over.max_attribute_bytes + 1u;
    CHECK(!validate_ray_tracing_pipeline_desc(over, nullptr));

    // Only a hit group may declare an any-hit or an intersection stage.
    RayTracingPipelineDesc misplaced = minimal_desc();
    misplaced.groups[0].has_any_hit = true;
    CHECK(!validate_ray_tracing_pipeline_desc(misplaced, nullptr));
}

TEST_CASE(rt_pipeline_publishes_handle_size_and_alignment) {
    // Invariant 7: the device-reported sizes are required, and the pipeline
    // publishes the record size derived from them.
    RayTracingPipelineDesc without = minimal_desc();
    without.handle_size = 0;
    CHECK(!validate_ray_tracing_pipeline_desc(without, nullptr));
    without = minimal_desc();
    without.group_alignment = 0;
    CHECK(!validate_ray_tracing_pipeline_desc(without, nullptr));

    RayTracingPipeline pipeline;
    std::string reason;
    CHECK(pipeline.create(minimal_desc(), &reason));
    CHECK(pipeline.handle_size() == 32u);
    CHECK(pipeline.group_alignment() == 64u);
    // round_up(32, 64) + 0 = 64: the handle bytes rounded up to the alignment.
    CHECK(pipeline.record_size(0u) == 64u);
    CHECK(pipeline.record_size(16u) == 80u);
    CHECK(pipeline.group_count(RayTracingGroupKind::RayGen) == 1u);
    CHECK(pipeline.group_count() == 1u);
    CHECK(pipeline.complete());

    RayTracingGroupKind kind = RayTracingGroupKind::Miss;
    CHECK(pipeline.group_index(0u, kind));
    CHECK(kind == RayTracingGroupKind::RayGen);
    CHECK(!pipeline.group_index(1u, kind));
}

TEST_CASE(rt_table_stride_zero_means_one_record) {
    // Invariant 8: slot 0 is always writable, any other slot needs a stride, and
    // the record size is published rather than recomputed.
    RayTracingPipeline pipeline;
    std::string reason;
    CHECK(pipeline.create(minimal_desc(), &reason));

    RayTracingPipelineDesc wide = minimal_desc();
    wide.groups.push_back(group(RayTracingGroupKind::Miss, "miss"));
    RayTracingPipeline two;
    CHECK(two.create(wide, &reason));

    ShaderBindingTableDesc zero;
    zero.ray_gen_slots = 1;
    zero.record_stride = 0;
    ShaderBindingTable table;
    CHECK(table.create(two, zero, &reason));
    CHECK(table.total_bytes() == two.record_size(0u));

    u32 offset = 0;
    CHECK(table.slot_offset(RayTracingGroupKind::RayGen, 0u, offset, &reason));
    CHECK(offset == 0u);
    CHECK(!table.slot_offset(RayTracingGroupKind::RayGen, 1u, offset, &reason));

    ShaderBindingTableDesc strided;
    strided.ray_gen_slots = 1;
    strided.miss_slots = 1;
    strided.record_stride = 96u;
    strided.local_binding_bytes = 32u;
    ShaderBindingTable strided_table;
    CHECK(strided_table.create(two, strided, &reason));
    // One record: round_up(32, 64) + 32 = 96.
    CHECK(strided_table.total_bytes() == 192u);
    CHECK(strided_table.slot_offset(RayTracingGroupKind::Miss, 0u, offset, &reason));
    CHECK(offset == 96u);
}

TEST_CASE(rt_table_slots_must_fit_the_pipeline) {
    // Invariant 4's other half: the table's slot counts cannot drift from the
    // pipeline's group counts.
    RayTracingPipeline pipeline;
    std::string reason;
    CHECK(pipeline.create(minimal_desc(), &reason));

    ShaderBindingTableDesc too_many;
    too_many.ray_gen_slots = 2;  // the pipeline declares one ray-gen group
    ShaderBindingTable table;
    CHECK(!table.create(pipeline, too_many, &reason));
    CHECK(!reason.empty());

    ShaderBindingTableDesc fits;
    fits.ray_gen_slots = 1;
    CHECK(table.create(pipeline, fits, &reason));
}

TEST_CASE(rt_trace_requires_positive_dimensions_and_its_own_table) {
    // Invariants 9 and 10: positive dimensions, its own pipeline and table, a
    // named ray-gen group, and a partial pipeline refused.
    RayTracingPipeline pipeline;
    std::string reason;
    CHECK(pipeline.create(minimal_desc(), &reason));
    ShaderBindingTableDesc desc;
    desc.ray_gen_slots = 1;
    ShaderBindingTable table;
    CHECK(table.create(pipeline, desc, &reason));

    RayTraceDispatch dispatch;
    dispatch.pipeline = &pipeline;
    dispatch.table = &table;
    dispatch.ray_gen_index = 0;
    dispatch.width = 0;
    dispatch.height = 720;
    dispatch.depth = 1;
    CHECK(!validate_trace(dispatch, &reason));
    dispatch.width = 1280;
    dispatch.height = 0;
    CHECK(!validate_trace(dispatch, &reason));
    dispatch.height = 720;
    dispatch.depth = 0;
    CHECK(!validate_trace(dispatch, &reason));
    dispatch.depth = 1;
    CHECK(validate_trace(dispatch, nullptr));

    // A foreign or missing table is refused.
    RayTraceDispatch foreign = dispatch;
    foreign.table = nullptr;
    CHECK(!validate_trace(foreign, nullptr));

    // One ray-gen group is named per trace; a miss group's index is not a ray-gen.
    RayTraceDispatch wrong = dispatch;
    wrong.ray_gen_index = 1;
    CHECK(!validate_trace(wrong, nullptr));

    // A partial pipeline cannot be traced.
    RayTracingPipelineDesc partial = minimal_desc();
    partial.partial = true;
    RayTracingPipeline partial_pipeline;
    CHECK(partial_pipeline.create(partial, &reason));
    CHECK(!partial_pipeline.complete());
    RayTraceDispatch partial_dispatch = dispatch;
    partial_dispatch.pipeline = &partial_pipeline;
    CHECK(!validate_trace(partial_dispatch, &reason));
}

TEST_CASE(rt_backend_without_tracing_refuses_loudly) {
    // Invariant 11: a backend that cannot trace answers the capability question
    // with false, so the interface refuses instead of silently no-opping.
    reset_backends_for_tests();
    CHECK(!backend_offers_ray_tracing(BackendId::Software));
    CHECK(!backend_offers_ray_tracing(BackendId::Null));
    CHECK(!backend_offers_ray_tracing(BackendId::Stub));
    CHECK(!backend_offers_ray_tracing(BackendId::None));

    // With a registered backend that does not offer the surface, the answer is
    // still false: the entry is a refusal, not a default.
    const BackendEntry* entry = find_backend(BackendId::Software);
    if (entry != nullptr) {
        CHECK(entry->create_ray_tracing_pipeline == nullptr);
    }
}

TEST_CASE(rt_group_kinds_are_a_closed_enum_of_four) {
    // Invariant 6: four kinds, one closest-hit per hit group, and no
    // shader-frequency type reaches the interface.
    CHECK(kRayTracingGroupKindCount == 4u);
    CHECK(std::string_view(ray_tracing_group_kind_name(RayTracingGroupKind::RayGen)) == "ray_gen");
    CHECK(std::string_view(ray_tracing_group_kind_name(RayTracingGroupKind::Miss)) == "miss");
    CHECK(std::string_view(ray_tracing_group_kind_name(RayTracingGroupKind::HitGroup)) ==
          "hit_group");
    CHECK(std::string_view(ray_tracing_group_kind_name(RayTracingGroupKind::Callable)) ==
          "callable");

    RayTracingPipelineDesc desc = minimal_desc();
    desc.groups[0].kind = static_cast<RayTracingGroupKind>(9);
    CHECK(!validate_ray_tracing_pipeline_desc(desc, nullptr));
}

TEST_CASE(rt_table_layout_advances_by_the_requested_stride) {
    // The stride the table publishes is the distance a dispatch steps between records, so the
    // layout a writer sees (region bases, region sizes, slot offsets) has to advance by that
    // same number. The two only agreed while a caller passed record_stride == record_size(),
    // which made every padded stride publish bases that the dispatch then stepped over and a
    // total_bytes() smaller than the span it covers.
    RayTracingPipelineDesc desc = minimal_desc();  // record size = round_up(32, 64) = 64
    desc.groups.push_back(group(RayTracingGroupKind::HitGroup, "hit0"));
    desc.groups.push_back(group(RayTracingGroupKind::HitGroup, "hit1"));
    RayTracingPipeline pipeline;
    std::string reason;
    CHECK(pipeline.create(desc, &reason));
    const u32 record = pipeline.record_size(0u);
    CHECK(record == 64u);

    ShaderBindingTableDesc layout;
    layout.ray_gen_slots = 1;
    layout.hit_group_slots = 2;
    layout.record_stride = 128u;  // one record padded up to the group base alignment
    ShaderBindingTable table;
    CHECK(table.create(pipeline, layout, &reason));

    CHECK(table.region_offset(RayTracingGroupKind::RayGen) == 0u);
    CHECK(table.region_size(RayTracingGroupKind::RayGen) == 128u);
    CHECK(table.region_offset(RayTracingGroupKind::HitGroup) == 128u);
    CHECK(table.region_size(RayTracingGroupKind::HitGroup) == 256u);
    CHECK(table.total_bytes() == 384u);

    // A writer and a dispatch agree on where a record lives.
    u32 first = 0;
    u32 second = 0;
    CHECK(table.slot_offset(RayTracingGroupKind::HitGroup, 0u, first, &reason));
    CHECK(table.slot_offset(RayTracingGroupKind::HitGroup, 1u, second, &reason));
    CHECK(first == table.region_offset(RayTracingGroupKind::HitGroup));
    CHECK(second - first == table.region_stride(RayTracingGroupKind::HitGroup));

    // A stride below one record would overlap entries: refused, not laid out on top.
    ShaderBindingTableDesc overlap = layout;
    overlap.record_stride = record - 1u;
    ShaderBindingTable bad;
    CHECK(!bad.create(pipeline, overlap, &reason));
    CHECK(!reason.empty());
}
