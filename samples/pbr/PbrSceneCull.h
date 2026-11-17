#pragma once

// Opt-in GPU-driven opaque path for the pbr sample (`--scene-cull`).
//
// Everything under this header is one idea: instead of one `vkCmdDrawIndexed` and one model-matrix
// uniform per draw item, the frame uploads a table of items, one compute dispatch culls them against the
// view frustum (and the previous frame's Hi-Z once wired), and the opaque pass issues one
// `draw_indexed_indirect_count` per *pipeline* over a shared geometry arena. The vertex stage reads each
// item's model from per-instance vertex attributes, so `firstInstance` (= item index inside the culler's
// table) is what selects the transform - the same mechanism Strata uses for its slot table.
//
// Items that cannot join an indirect batch keep the old path and are simply not in any group:
//   * alpha-masked items need their own material descriptor set per draw for the cutout texture,
//   * skinned items need the skin cache set and a different vertex module,
//   * virtual-textured items select a different fragment family,
//   * Strata page items already have their own indirect path,
//   * items whose material permutation differs need a different fragment module, and one indirect call
//     has exactly one pipeline.
//
// A group is therefore "same pipeline, static opaque geometry". The material is NOT part of the key: the
// batch fragment family reads its whole material block (base colour, emissive, roughness, texture slots)
// from a per-item table in a storage buffer, so one indirect call draws every static opaque item that
// shares a pipeline no matter how many materials they use. Groups with a single item are dropped: an
// indirect call for one triangle batch is strictly more work than a direct draw, and dropping them keeps
// the flag from slowing the common case down.
//
// The table is also why the flag needs the bindless material path: a per-material descriptor set can only
// describe one texture set per draw, so the batch family samples the shared texture array and takes each
// item's slots from its table row.

#include "PbrSceneTypes.h"

#include "cull/GeometryArena.h"
#include "cull/SceneCuller.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace whale::pbr_sample {

// CPU copies of a mesh's geometry, kept from scene build so the arena can be packed. `hash` decides
// sharing: the sample builds the same box many times and the arena should hold it once.
struct SceneCullArenaSource {
    const renderer::Mesh* mesh = nullptr;
    std::vector<renderer::MeshVertex> vertices;
    std::vector<u32> indices;
    u64 hash = 0;
};

// One row per draw item, as the batch vertex stage reads it. This is a *draw* record, not the 432-byte
// MaterialUniforms block: only what the forward PBR permutations consume travels, so the table stays
// small and the vertex stage can hand the fields to the fragment as flat varyings.
struct SceneCullMaterialRow {
    Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 emissive{};
    // metallic, roughness, normal scale, occlusion strength
    Vec4 params{};
    // uv offset.xy, uv scale.xy
    Vec4 uv_transform{0.0f, 0.0f, 1.0f, 1.0f};
    // base, normal, orm, emissive array slots
    std::array<u32, 4> texture_slots{};
    // flags, array capacity, toon-ramp slot, alpha cutoff bits
    std::array<u32, 4> packed{};
};
static_assert(sizeof(SceneCullMaterialRow) == 96, "batch material rows are packed for std430");

struct SceneCullGroup {
    // Shader key (permutation | skinned) and raster state the batch is drawn with. Equal keys share a
    // pipeline, which is the hard requirement for one indirect call.
    u32 shader_key = 0;
    bool double_sided = false;
    // First item's material, bound at set 1 only so the pipeline layout is complete. The fragment stage
    // reads the real values per item from the material table at set 8.
    const renderer::Material* material = nullptr;
    // Items in this group, as indices into the sample's draw item list.
    std::vector<u32> item_indices;
    // The same items in the culler's packed form, kept so a second consumer (the sun shadow cascades)
    // can cull the identical set against a different view-projection without re-deriving the arena
    // offsets. Their `id` is the draw-item index, so the group's model buffer addresses them directly.
    std::vector<renderer::cull::SceneCullItem> cull_items;
    std::unique_ptr<renderer::cull::SceneCuller> culler;
};

class SceneCullSetup {
public:
    SceneCullSetup();
    ~SceneCullSetup();
    SceneCullSetup(const SceneCullSetup&) = delete;
    SceneCullSetup& operator=(const SceneCullSetup&) = delete;

    // Packs the arena and builds one culler per eligible pipeline group. `cull_spirv` is
    // scene_cull.comp.spv. Returns false (and leaves `active()` false) when nothing is eligible or a
    // device resource fails, so the caller can log and keep the per-item path.
    [[nodiscard]] bool build(rhi::Device& device, std::span<const u8> cull_spirv,
                             std::span<const SceneCullArenaSource> sources,
                             std::span<DrawItem> items,
                             const rhi::DescriptorSetLayout& material_table_layout,
                             const renderer::Material* fallback_material);

    [[nodiscard]] bool active() const { return active_; }
    [[nodiscard]] u32 group_count() const { return static_cast<u32>(groups_.size()); }
    [[nodiscard]] u32 item_count() const { return item_count_; }
    // Groups after build(); the sample records culls from this list and draws from the same one.
    [[nodiscard]] std::span<const SceneCullGroup> groups() const { return groups_; }
    [[nodiscard]] std::span<const u32> batched_items() const { return batched_items_; }
    [[nodiscard]] const rhi::Buffer& vertex_arena() const { return *vertex_arena_; }
    [[nodiscard]] const rhi::Buffer& index_arena() const { return *index_arena_; }
    // Per-frame descriptor set holding the item material table (set 8 of the batch pipeline layout).
    [[nodiscard]] const rhi::DescriptorSet& material_table_set(u32 frame) const {
        return *material_table_sets_[frame % material_table_sets_.size()];
    }
    // One row per draw item, indexed by `firstInstance`. Uploaded at record() time, after the caller has
    // pushed this frame's values into the materials.
    [[nodiscard]] bool upload_material_table(rhi::Device& device, std::span<const DrawItem> items,
                                             u32 frame);

    // Uploads nothing and re-culls every group. Called from a compute pass that the opaque pass depends
    // on, so the argument and count buffers are ready when the draw reads them. `mips` + `pyramid` are
    // the previous frame's min/max depth pyramid (cull::scene_cull_mip_views); passing an empty list
    // keeps the cut frustum-only, which is what the first frame and every camera cut use.
    [[nodiscard]] bool record(rhi::CommandList& commands, const Mat4& view_projection, u64 frame_index,
                              std::span<const renderer::cull::SceneCullMip> mips,
                              u32 viewport_width, u32 viewport_height, u32 padding_texels,
                              const rhi::Buffer* pyramid);

    // Releases every device object. The sample destroys the device explicitly before its locals go out
    // of scope, so a holder of GPU buffers has to be told to let go first.
    void destroy();

    // True when `item_index` is drawn by a group; the caller skips its per-item draw.
    [[nodiscard]] bool is_batched(u32 item_index) const { return item_batched_[item_index] != 0u; }

private:
    bool active_ = false;
    u32 item_count_ = 0;
    std::unique_ptr<rhi::Buffer> vertex_arena_;
    std::unique_ptr<rhi::Buffer> index_arena_;
    std::vector<SceneCullGroup> groups_;
    std::vector<u32> batched_items_;
    // One byte per draw item: `is_batched()` must not scan every group per item.
    std::vector<u8> item_batched_;
    std::vector<std::unique_ptr<rhi::Buffer>> material_table_buffers_;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> material_table_sets_;
};

// One batch the grouping pass produced, before any device object exists. `items` are indices into the
// draw item list, in list order.
struct SceneCullBatchPlan {
    u32 shader_key = 0;
    bool double_sided = false;
    std::vector<u32> items;
};

// The grouping rule, separated from the device half so it can be tested exactly: items are batched only
// when one indirect call can draw all of them - same pipeline (permutation + side), static opaque
// geometry, in the arena, and at least two of them. Everything else stays on the per-item path.
[[nodiscard]] std::vector<SceneCullBatchPlan> scene_cull_plan(
    std::span<const DrawItem> items, std::span<const renderer::Mesh* const> arena_meshes);

// True when a batch row can describe this material. The row carries base colour, emissive, PBR params,
// uv tiling, texture slots, flags and the cutout threshold; toon, lobe, face and layered materials read
// more than that, so they must keep the per-item path instead of being shaded with zeros.
[[nodiscard]] bool scene_cull_material_batchable(u32 material_flags);

// FNV-1a over a mesh's vertex and index bytes. Content addressing needs a stable hash, not a good one.
[[nodiscard]] u64 scene_cull_source_hash(std::span<const renderer::MeshVertex> vertices,
                                         std::span<const u32> indices);

} // namespace whale::pbr_sample
