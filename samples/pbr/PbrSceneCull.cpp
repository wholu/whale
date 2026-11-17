#include "PbrSceneCull.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace whale::pbr_sample {
namespace {

constexpr u32 kMaxItems = 4096u;

u64 fnv1a(u64 hash, const void* data, usize bytes) {
    const auto* bytes_data = static_cast<const u8*>(data);
    for (usize index = 0; index < bytes; ++index) {
        hash ^= bytes_data[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

// Items that can share one pipeline and one indirect call. Everything else stays on the per-item path;
// the reasons are in PbrSceneCull.h and are deliberately not "temporarily unsupported".
// Flags a batch row does not carry. The row holds base colour, emissive, PBR params, uv tiling, texture
// slots, flags and the cutout threshold; toon, lobe, face and layered materials read more than that, so
// batching one would shade it with zeros instead of its authored controls.
constexpr u32 kUnbatchedMaterialFlags =
    renderer::MaterialFlagToon | renderer::MaterialFlagToonPbrSpecular |
    renderer::MaterialFlagHair | renderer::MaterialFlagSkin |
    renderer::MaterialFlagLayeredCoverageMask | renderer::MaterialFlagEye |
    renderer::MaterialFlagClearcoat | renderer::MaterialFlagSheen |
    renderer::MaterialFlagAnisotropy | renderer::MaterialFlagTransmission;

bool item_is_eligible(const DrawItem& item) {
    if (!scene_cull_material_batchable(item.material != nullptr ? item.material->uniforms().flags : 0u)) {
        return false;
    }
    if (item.mesh == nullptr || item.material == nullptr || item.strata != nullptr ||
        item.skin_cache != nullptr || item.skinned || item.alpha_mask || item.vtex != nullptr) {
        return false;
    }
    return true;
}

// Batch identity: one indirect call has one pipeline, so only the pipeline key and the raster state
// (side) matter. The material is per item and travels in the set-8 table.
struct GroupKey {
    u32 permutation = 0;
    bool double_sided = false;
    [[nodiscard]] bool operator==(const GroupKey& other) const {
        return permutation == other.permutation && double_sided == other.double_sided;
    }
};

struct GroupKeyHash {
    [[nodiscard]] usize operator()(const GroupKey& key) const {
        return static_cast<usize>(static_cast<u64>(key.permutation) * 2u +
                                  (key.double_sided ? 1u : 0u));
    }
};

} // namespace

bool scene_cull_material_batchable(u32 material_flags) {
    return (material_flags & kUnbatchedMaterialFlags) == 0u;
}

u64 scene_cull_source_hash(std::span<const renderer::MeshVertex> vertices,
                           std::span<const u32> indices) {
    u64 hash = 1469598103934665603ull;
    hash = fnv1a(hash, vertices.data(), vertices.size() * sizeof(renderer::MeshVertex));
    hash = fnv1a(hash, indices.data(), indices.size() * sizeof(u32));
    return hash;
}

std::vector<SceneCullBatchPlan> scene_cull_plan(std::span<const DrawItem> items,
                                               std::span<const renderer::Mesh* const> arena_meshes) {
    std::unordered_map<GroupKey, u32, GroupKeyHash> group_index;
    std::vector<SceneCullBatchPlan> plan;
    for (u32 item_index = 0; item_index < items.size(); ++item_index) {
        const DrawItem& item = items[item_index];
        if (!item_is_eligible(item)) {
            continue;
        }
        // A mesh that was not recorded into the arena cannot be batched: its draw would read another
        // mesh's vertices.
        if (std::find(arena_meshes.begin(), arena_meshes.end(), item.mesh) == arena_meshes.end()) {
            continue;
        }
        const GroupKey key{item.material->permutation(), item.double_sided};
        const auto existing = group_index.find(key);
        if (existing == group_index.end()) {
            group_index.emplace(key, static_cast<u32>(plan.size()));
            plan.push_back(SceneCullBatchPlan{});
            plan.back().shader_key = key.permutation;
            plan.back().double_sided = key.double_sided;
            plan.back().items.push_back(item_index);
        } else {
            plan[existing->second].items.push_back(item_index);
        }
    }
    // A single-item batch is a direct draw with more steps, so those items go back to the old path.
    plan.erase(std::remove_if(plan.begin(), plan.end(),
                              [](const SceneCullBatchPlan& batch) { return batch.items.size() < 2u; }),
               plan.end());
    return plan;
}

SceneCullSetup::SceneCullSetup() = default;
SceneCullSetup::~SceneCullSetup() = default;

void SceneCullSetup::destroy() {
    active_ = false;
    groups_.clear();
    batched_items_.clear();
    item_batched_.clear();
    vertex_arena_.reset();
    index_arena_.reset();
    material_table_sets_.clear();
    material_table_buffers_.clear();
}

bool SceneCullSetup::build(rhi::Device& device, std::span<const u8> cull_spirv,
                           std::span<const SceneCullArenaSource> sources,
                           std::span<DrawItem> items,
                           const rhi::DescriptorSetLayout& material_table_layout,
                           const renderer::Material* fallback_material) {
    active_ = false;
    destroy();
    groups_.clear();
    batched_items_.clear();
    item_count_ = static_cast<u32>(items.size());
    item_batched_.assign(items.size(), 0u);
    if (item_count_ > kMaxItems) {
        // The item table is one row per draw item because the indirect arguments carry draw-item rows.
        WHALE_LOG_WARN("scene-cull", "not enabled: {} draw items exceed the {} row table", item_count_,
                     kMaxItems);
        return false;
    }
    if (cull_spirv.empty() || sources.empty() || items.empty()) {
        WHALE_LOG_WARN("scene-cull", "not enabled: shader, arena or draw items are missing");
        return false;
    }

    // --- arena -------------------------------------------------------------
    std::vector<renderer::cull::ArenaMeshDesc> mesh_descs(sources.size());
    for (usize index = 0; index < sources.size(); ++index) {
        renderer::cull::ArenaMeshDesc& desc = mesh_descs[index];
        desc.vertex_count = static_cast<u32>(sources[index].vertices.size());
        desc.vertex_stride = sizeof(renderer::MeshVertex);
        desc.index_count = static_cast<u32>(sources[index].indices.size());
        desc.index_bytes = 4u;
        desc.content_hash = sources[index].hash;
    }
    renderer::cull::ArenaLimits limits;
    limits.vertex_stride = sizeof(renderer::MeshVertex);
    const renderer::cull::ArenaLayout layout = renderer::cull::arena_plan(mesh_descs, limits);
    if (!layout.valid()) {
        WHALE_LOG_WARN("scene-cull", "arena layout failed: {}", layout.error);
        return false;
    }

    std::vector<renderer::MeshVertex> vertices(layout.vertex_count);
    std::vector<u32> indices(static_cast<usize>(layout.index_bytes) / 4u, 0u);
    for (usize index = 0; index < sources.size(); ++index) {
        const renderer::cull::ArenaEntry& entry = layout.entries[index];
        std::copy(sources[index].vertices.begin(), sources[index].vertices.end(),
                  vertices.begin() + entry.vertex_offset);
        std::copy(sources[index].indices.begin(), sources[index].indices.end(),
                  indices.begin() + static_cast<usize>(entry.index_offset) / 4u);
    }
    vertex_arena_ = device.create_buffer(vertices.data(),
                                         vertices.size() * sizeof(renderer::MeshVertex),
                                         rhi::BufferUsage::Vertex);
    index_arena_ = device.create_buffer(indices.data(), indices.size() * sizeof(u32),
                                        rhi::BufferUsage::Index);
    if (!vertex_arena_ || !index_arena_) {
        WHALE_LOG_WARN("scene-cull", "arena upload failed");
        return false;
    }

    std::unordered_map<const renderer::Mesh*, usize> mesh_entries;
    for (usize index = 0; index < sources.size(); ++index) {
        mesh_entries.emplace(sources[index].mesh, index);
    }

    // --- groups ------------------------------------------------------------
    std::vector<const renderer::Mesh*> arena_meshes(sources.size());
    for (usize index = 0; index < sources.size(); ++index) {
        arena_meshes[index] = sources[index].mesh;
    }
    const std::vector<SceneCullBatchPlan> plan = scene_cull_plan(items, arena_meshes);
    for (const SceneCullBatchPlan& batch : plan) {
        SceneCullGroup group;
        group.shader_key = batch.shader_key;
        group.double_sided = batch.double_sided;
        group.material = fallback_material != nullptr ? fallback_material
                                                     : items[batch.items.front()].material;
        group.item_indices = batch.items;
        groups_.push_back(std::move(group));
    }
    if (groups_.empty()) {
        WHALE_LOG_INFO("scene-cull", "not enabled: no pipeline has more than one static opaque item");
        return false;
    }

    // --- material table (set 8) -------------------------------------------
    // One row per draw item. The batch fragment reads `rows[gl_InstanceIndex]`, and `firstInstance` is
    // the item index, so no second lookup is needed.
    const usize row_bytes = sizeof(SceneCullMaterialRow);
    const usize table_bytes = items.size() * row_bytes;
    for (u32 frame = 0; frame < device.frames_in_flight(); ++frame) {
        std::vector<u8> zeros(table_bytes, 0u);
        std::unique_ptr<rhi::Buffer> buffer = device.create_buffer(
            zeros.data(), zeros.size(), rhi::BufferUsage::StorageDynamic);
        if (!buffer) {
            WHALE_LOG_WARN("scene-cull", "material table allocation failed");
            return false;
        }
        std::unique_ptr<rhi::DescriptorSet> set = device.create_descriptor_set(material_table_layout);
        if (!set) {
            WHALE_LOG_WARN("scene-cull", "material table descriptor set allocation failed");
            return false;
        }
        set->write_storage_buffer(0, *buffer);
        material_table_buffers_.push_back(std::move(buffer));
        material_table_sets_.push_back(std::move(set));
    }

    // --- one culler per group ---------------------------------------------
    u32 culler_failures = 0;
    for (SceneCullGroup& group : groups_) {
        std::vector<renderer::cull::SceneCullItem> cull_items(group.item_indices.size());
        // Rows are addressed by draw-item index, never by slot: every batch of a frame shares the model
        // buffer and the material table, so a per-batch slot number would read another batch's rows as
        // soon as the first batch does not start at item 0.
        std::vector<Mat4> models(item_count_, Mat4::identity());
        for (usize slot = 0; slot < group.item_indices.size(); ++slot) {
            const u32 item_index = group.item_indices[slot];
            const DrawItem& item = items[item_index];
            const renderer::cull::ArenaEntry& entry = layout.entries[mesh_entries[item.mesh]];
            const renderer::Submesh submesh = item.mesh->submesh(item.submesh);
            renderer::cull::SceneCullItem& cull_item = cull_items[slot];
            cull_item.bounds = item.bounds;
            cull_item.index_count = submesh.index_count;
            cull_item.first_index =
                static_cast<u32>(entry.index_offset / 4u) + submesh.first_index;
            cull_item.vertex_offset = entry.vertex_offset;
            cull_item.id = item_index;
            models[item_index] = item.model;
        }

        renderer::cull::SceneCullDesc desc;
        desc.compute_spirv = cull_spirv;
        // The item table is sized for the whole scene, not for this batch: the arguments are compacted
        // per batch but the row ids they carry are draw-item indices.
        desc.max_items = std::min<u32>(item_count_, kMaxItems);
        desc.max_viewport_width = 4096u;
        desc.max_viewport_height = 4096u;
        desc.frame_slots = device.frames_in_flight();
        desc.models_as_vertex = true;
        group.culler = std::make_unique<renderer::cull::SceneCuller>(device, desc);
        group.cull_items = cull_items;
        if (!group.culler->valid() || !group.culler->set_items(group.cull_items) ||
            !group.culler->set_models(models)) {
            WHALE_LOG_WARN("scene-cull", "culler failed for permutation {}{}",
                         group.shader_key, group.double_sided ? " (double sided)" : "");
            group.culler.reset();
            ++culler_failures;
        }
    }
    if (culler_failures != 0u) {
        groups_.erase(std::remove_if(groups_.begin(), groups_.end(),
                                     [](const SceneCullGroup& group) {
                                         return group.culler == nullptr;
                                     }),
                      groups_.end());
        std::fill(item_batched_.begin(), item_batched_.end(), 0u);
        batched_items_.clear();
        for (const SceneCullGroup& group : groups_) {
            for (u32 item_index : group.item_indices) {
                item_batched_[item_index] = 1u;
                batched_items_.push_back(item_index);
            }
        }
    }
    if (groups_.empty()) {
        return false;
    }

    // Both bookkeeping views come from the same group list so `is_batched()` and the draw pass can never
    // disagree about who owns an item.
    for (const SceneCullGroup& group : groups_) {
        for (u32 item_index : group.item_indices) {
            items[item_index].scene_batched = true;
            item_batched_[item_index] = 1u;
            batched_items_.push_back(item_index);
        }
    }
    active_ = true;
    WHALE_LOG_INFO("scene-cull",
                 "GPU-driven opaque path: {} group(s), {} of {} item(s), arena {:.1f} KiB vertices / "
                 "{:.1f} KiB indices, {} shared mesh(es)",
                 groups_.size(), batched_items_.size(), items.size(),
                 static_cast<f64>(layout.vertex_bytes) / 1024.0,
                 static_cast<f64>(layout.index_bytes) / 1024.0, layout.shared_meshes);
    return true;
}

bool SceneCullSetup::upload_material_table(rhi::Device& device, std::span<const DrawItem> items,
                                           u32 frame) {
    if (!active_ || material_table_buffers_.empty() || items.size() != item_count_) {
        return false;
    }
    rhi::Buffer& buffer = *material_table_buffers_[frame % material_table_buffers_.size()];
    std::vector<SceneCullMaterialRow> rows(items.size());
    for (usize index = 0; index < items.size(); ++index) {
        const DrawItem& item = items[index];
        if (item.material == nullptr) {
            continue;
        }
        const renderer::MaterialUniforms& uniforms = item.material->uniforms();
        SceneCullMaterialRow& row = rows[index];
        row.base_color = uniforms.base_color;
        row.emissive = uniforms.emissive;
        row.params = uniforms.params;
        row.uv_transform = uniforms.uv_transform;
        for (u32 slot = 0; slot < 4u; ++slot) {
            row.texture_slots[slot] = uniforms.texture_indices[slot];
        }
        row.packed[0] = uniforms.flags;
        row.packed[1] = uniforms.bindless_params[0];
        row.packed[2] = uniforms.bindless_params[1];
        // The shader decodes this with uintBitsToFloat, so the cutoff needs no second varying.
        u32 cutoff_bits = 0u;
        std::memcpy(&cutoff_bits, &uniforms.alpha_cutoff, sizeof(cutoff_bits));
        row.packed[3] = cutoff_bits;
    }
    (void)device;
    return buffer.write(rows.data(), rows.size() * sizeof(SceneCullMaterialRow));

}

bool SceneCullSetup::record(rhi::CommandList& commands, const Mat4& view_projection, u64 frame_index,
                            std::span<const renderer::cull::SceneCullMip> mips, u32 viewport_width,
                            u32 viewport_height, u32 padding_texels, const rhi::Buffer* pyramid) {
    if (!active_) {
        return false;
    }
    bool recorded = false;
    for (SceneCullGroup& group : groups_) {
        if (group.culler == nullptr) {
            continue;
        }
        // An empty mip list is what makes the shader skip the occlusion walk entirely, so a frame
        // without a usable pyramid is a plain frustum cull rather than a test against stale depth.
        recorded = group.culler->record(commands, frame_index, view_projection, mips, viewport_width,
                                        viewport_height, padding_texels, pyramid) ||
                   recorded;
    }
    return recorded;
}

} // namespace whale::pbr_sample
