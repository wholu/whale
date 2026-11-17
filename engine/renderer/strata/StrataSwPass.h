#pragma once

// GPU half of the Strata software raster. The pass owns a two-buffer visibility target
// (R32_UINT depth and R32_UINT triangle id, the 64-bit key split into two 32-bit stores),
// a resolve target and the compute pipelines that clear, rasterise and resolve it.
//
// The shaders do not assume 64-bit image atomics. The raster is two dispatches over the same
// triangle list:
//
// depth dispatch atomicMin(depth[pixel], quantised_ndc_z)
// id dispatch if depth[pixel] == this fragment's depth, atomicMin(id[pixel], triangle)
//
// After the depth dispatch has completed, the smallest id at the winning depth is the same
// pixel a 64-bit atomicMin of (depth << 32 | id) would select. The trade is one extra pass
// over covered fragments; there is no ordering or tie-break difference. `docs/strata-sw.md`
// records the alternative 64-bit-image path and why the RHI does not expose it here.
//
// The preview target is per frame slot so a frame that samples its preview while the next
// frame records never aliases the previous image. Visibility buffers are per slot for the
// same reason.

#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"
#include "strata/StrataSwRaster.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer::strata {

inline constexpr u32 kStrataSwMaxFrameSlots = 3;
inline constexpr u32 kStrataSwBindingTriangles = 0;
inline constexpr u32 kStrataSwBindingDepth = 1;
inline constexpr u32 kStrataSwBindingId = 2;
inline constexpr u32 kStrataSwBindingStats = 3;
inline constexpr u32 kStrataSwBindingPreview = 4;
// The visibility raster owns alpha-mask coverage, so it binds the same material table and texture
// array the GBuffer resolve samples. Binding 6 is only present on the textured permutation (a
// device with descriptor indexing); the base permutation keeps every material opaque.
inline constexpr u32 kStrataSwBindingMaterials = 5;
inline constexpr u32 kStrataSwBindingTextures = 6;
// Compact skin/bind record (input) plus the raster's resolved clip-position output. The record is
// 432 bytes. In the default layout it is uploaded once per positional triangle (Skinned or
// WorldPositionOffset), never for static ones, and a fully static scene uploads one dummy record.
// With the opt-in `StrataSwPassDesc::per_item_skin_records` the table instead holds one record per
// distinct (cluster/item, skin-input) group (see `strata_sw_build_per_item_skin_index_table`), the
// side table becomes a per-item map, and a fully static scene uploads no skin/side table at all.
// Binding 9 is the u32 side index (0xFFFFFFFF = static) that resolves the record slot, so the
// 256-byte TriangleRecord stays untouched in both layouts.
inline constexpr u32 kStrataSwBindingSkin = 7;
// Per-triangle compact skin-record index (u32 side table). Static triangles store 0xFFFFFFFF and
// never read the skin table; positional triangles store their record in the positional-only
// 432-byte table. With the per-item opt-in, several positional triangles may name the same slot
// (their skin inputs are identical); the slot is still bounded by the record count. Keeping the
// index beside the record rather than inside it preserves the 256-byte TriangleRecord bytes.
inline constexpr u32 kStrataSwBindingSkinIndex = 9;
// Frame view matrices followed by at most kStrataSwMaxSkinPalettes * kStrataSwMaxSkinBones
// matrices. Triangles reference a palette by index, so a palette is uploaded once, not per triangle.
inline constexpr u32 kStrataSwBindingSkinPalettes = 8;
// Visibility -> GBuffer resolve fragment set. The names mirror the compute bindings but are a
// separate layout because the material table is fragment-only.
inline constexpr u32 kStrataSwGbufferBindingTriangles = 0;
inline constexpr u32 kStrataSwGbufferBindingDepth = 1;
inline constexpr u32 kStrataSwGbufferBindingId = 2;
inline constexpr u32 kStrataSwGbufferBindingMaterials = 3;
// Combined image sampler array: slot 0 is the 1x1 fallback, slot i+1 is uploaded texture i.
// Only present on the textured permutation.
inline constexpr u32 kStrataSwGbufferBindingTextures = 4;
// The same skin record buffer the raster wrote: the resolve reads its resolved clip positions.
inline constexpr u32 kStrataSwGbufferBindingSkin = 5;
// The same per-triangle compact skin-record index table the raster reads.
inline constexpr u32 kStrataSwGbufferBindingSkinIndex = 6;
// The padded palette table. The fragment resolve deforms a skinned triangle's bind-space
// normals/tangents with the blended upper-left 3x3, so it needs the same table the raster's vertex
// stage used. The buffer layout is unchanged; this is a second binding, not a second upload.
inline constexpr u32 kStrataSwGbufferBindingSkinPalettes = 7;
inline constexpr u32 kStrataSwGbufferTextureCapacity = 16;

// Separate descriptor layout for the opt-in weighted-blended OIT pipelines. It is allocated only
// when StrataSwPassDesc::weighted_blended_oit is true, so the base compute layout (bindings 0..9)
// and every existing descriptor byte are unchanged when the opt-in is off.
inline constexpr u32 kStrataSwOitBindingTriangles = 0;
inline constexpr u32 kStrataSwOitBindingMaterials = 1;
inline constexpr u32 kStrataSwOitBindingAccum = 2;
inline constexpr u32 kStrataSwOitBindingTarget = 3;
// Textured accumulation permutation only: the same sampled material array the visibility raster
// binds (slot 0 is the 1x1 fallback, slots 1..N the uploaded textures). The untextured module does
// not declare it, so the default pass keeps exactly four bindings.
inline constexpr u32 kStrataSwOitBindingTextures = 4;

// --- Opt-in exact-ordering OIT permutation bindings ---------------------------------
//
// Separate table from the weighted permutation above so its buffers stay untouched:
// 0 triangles, 1 materials, 2 fragment store, 3 per-pixel counters, 4 resolved target,
// and 5 the sampled material array on the textured permutation.
inline constexpr u32 kStrataSwOitExactBindingTriangles = 0;
inline constexpr u32 kStrataSwOitExactBindingMaterials = 1;
inline constexpr u32 kStrataSwOitExactBindingFragments = 2;
inline constexpr u32 kStrataSwOitExactBindingCounters = 3;
inline constexpr u32 kStrataSwOitExactBindingTarget = 4;
inline constexpr u32 kStrataSwOitExactBindingTextures = 5;
// Fragment records per pixel in the store, matching kOitExactCapacity in
// shaders/glsl/include/strata_sw_oit_exact.glsl and the CPU oracle.
inline constexpr u32 kStrataSwOitExactCapacity = 8u;
inline constexpr u32 kStrataSwOitExactWords = 3u;

// Upload-record sizes shared with the shader layouts. The 256-byte triangle record is unchanged;
// the 432-byte skin record is allocated only for positional triangles and the side index table
// costs one u32 per submitted triangle (one never-read dummy when the scene is fully static) in
// the default layout. The per-item opt-in shrinks the record table to one entry per distinct skin
// input and drops both tables entirely for a fully static scene.
inline constexpr u32 kStrataSwTriangleRecordBytes = 256;
inline constexpr u32 kStrataSwSkinRecordBytes = 432;
inline constexpr u32 kStrataSwSkinIndexBytes = 4;

// Debug resolve modes shared with shaders/glsl/strata_sw_resolve.comp.
inline constexpr u32 kStrataSwResolveTriangles = 0;
inline constexpr u32 kStrataSwResolveClusters = 1;
inline constexpr u32 kStrataSwResolveDepth = 2;

// Per-item opt-in mirror of `strata_sw_build_skin_index_table()`. Declared here (rather than in
// StrataSwRaster.h) because this is the only header the pass exposes for the new layout.
//
// One 432-byte skin record cannot represent a whole item: the record stores three *per-corner*
// bind positions, joints, weights and WPO offsets, and the raster's depth dispatch writes the
// resolved clip positions back into that record. Two different triangles of one item therefore
// cannot safely share a single slot — their per-corner inputs differ, so concurrent writes would
// race and the last writer's clip positions would be used for both triangles. The safe grouping
// key is (cluster_id, every field uploaded into a skin record), which collapses repeated geometry
// inside one item and keeps distinct corners in distinct records. See docs §8.
//
// `has_previous_view` mirrors set_triangles(): without a previous view the previous position,
// palette and WPO fields collapse to their current values and are keyed that way. `record_count`
// receives the number of distinct records (0 when no triangle is positional).
[[nodiscard]] std::vector<u32> strata_sw_build_per_item_skin_index_table(
    std::span<const StrataSwTriangle> triangles, bool has_previous_view, u32* record_count);

struct StrataSwPassDesc {
    u32 width = 0;
    u32 height = 0;
 // 0 selects Device::frames_in_flight(), clamped to [1, kStrataSwMaxFrameSlots].
    u32 frame_slots = 0;
    u32 resolve_mode = kStrataSwResolveTriangles;
 // Also read strata_sw_gbuffer.{vert,frag}.spv and build the deferred GBuffer resolve
 // pipeline. Off by default so the debug-preview pass does not need the extra modules.
    bool gbuffer = false;
 // Opt in to the per-item compact skin layout: one 432-byte record per distinct
 // (cluster/item, skin-input) group instead of one per positional triangle, with a per-item
 // side table and no skin/side allocation at all for a fully static scene. Off by default;
 // when off, every uploaded byte and visibility_bytes() value is unchanged. The raster and
 // GBuffer shaders need no permutation — the side table still maps each triangle to a slot.
    bool per_item_skin_records = false;

 // Opt-in weighted-blended OIT subset,

 // resolve dispatch after the existing depth/id dispatches, plus a per-slot accumulation buffer
 // and packed RGBA8 resolved target. OFF keeps every pipeline, buffer, visibility_bytes() value
 // and readback byte exactly as before. HONEST LIMITS: no froxel volume, no exact-front-layer

 // OIT path; see strata_sw_oit.glsl and StrataSwRaster.h for the full list.
    bool weighted_blended_oit = false;
 // Weight w(z) = clamp(pow(DepthStart / z, Exponent), WeightFloor, 1). Only ratios matter, so
 // DepthStart is a depth-normalisation knob (0.05 by default) rather than a camera near plane.
    f32 oit_depth_start = 0.05f;
    f32 oit_exponent = 2.0f;
    f32 oit_weight_floor = 1.0f / 255.0f;
 // Backface culling for OIT fragments, mirroring StrataSwView::backface_cull in the CPU oracle.
    bool oit_backface_cull = true;
    Vec4 oit_background{0.0f, 0.0f, 0.0f, 0.0f};
 // Optional directory for the two OIT compute modules when they are not shipped beside the
 // base shaders (tests compile them into the test-shader directory). Empty means
 // `shader_directory`. Ignored when weighted_blended_oit is false.
    std::filesystem::path oit_shader_directory;

 // Opt-in exact-ordering OIT permutation. Independent of the weighted-blended
 // subset above: this one keeps every submitted layer in a per-pixel fragment list
 // (fixed capacity) and composites them back-to-front source-over in the resolve, so
 // the result is order-exact rather than a weighted approximation. OFF allocates
 // nothing extra and changes no existing byte. The two permutations share the same
 // per-slot target buffer words (one packed RGBA8 per pixel plus two counters), so
 // only one of them should be enabled at a time; when both are on, this one wins the
 // record and the readback.
    bool oit_exact_order = false;
 // Optional directory for the exact-ordering modules, like oit_shader_directory
 // above. Empty means `shader_directory`.
    std::filesystem::path oit_exact_shader_directory;
};

class StrataSwPass {
public:
    StrataSwPass();
    ~StrataSwPass();

    StrataSwPass(const StrataSwPass&) = delete;
    StrataSwPass& operator=(const StrataSwPass&) = delete;

 // Reads strata_sw_clear.comp.spv, strata_sw_raster.comp.spv,
 // strata_sw_resolve.comp.spv, strata_sw_preview.vert.spv and strata_sw_preview.frag.spv
 // from `shader_directory`. Requires compute and storage-image support.
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              const StrataSwPassDesc& desc);
    void destroy();

    [[nodiscard]] bool valid() const {
 // A failed resize clears width_/height_ and the slots, so a pass with live pipelines
 // but no visibility storage is not usable.
        return device_ != nullptr && pipeline_raster_ != nullptr && width_ != 0u &&
               height_ != 0u && slots_[0].depth != nullptr && slots_[0].id != nullptr &&
               (!oit_enabled_ || (pipeline_oit_accum_ != nullptr &&
                                  pipeline_oit_resolve_ != nullptr && oit_layout_ != nullptr &&
                                  slots_[0].oit_accum != nullptr && slots_[0].oit_target != nullptr &&
                                  slots_[0].oit_set != nullptr));
    }
 // Reallocates the per-slot visibility buffers and preview textures for a new extent.
 // Pipelines, triangle records, materials and texture slots survive. Call only with the
 // device idle (the host rebuilds the frame graph after wait_idle()); the old slot
 // resources are destroyed immediately.
    [[nodiscard]] bool resize(u32 width, u32 height);
    [[nodiscard]] u32 width() const { return width_; }
    [[nodiscard]] u32 height() const { return height_; }
    [[nodiscard]] u32 triangle_count() const { return triangle_count_; }
    [[nodiscard]] u32 slot_count() const { return slot_count_; }
    [[nodiscard]] u32 resolve_mode() const { return resolve_mode_; }
    void set_resolve_mode(u32 mode) {
        resolve_mode_ = mode % 3u;
    }

 // Transforms the triangles by `view_projection` and uploads the vertex/attribute raster
 // records. The triangle index in this span is the low half of the visibility key, so the
 // caller must keep the order stable across frames it compares. Passing an empty span is
 // valid and leaves the pass in its cleared state.
 //
 // `prev_view_projection` supplies last frame's camera matrix. The record bakes the previous
 // clip positions from it and each triangle's previous vertex position/palette/WPO, so the
 // resolve writes mesh-path velocity. Passing null makes the previous frame identical to the
 // current one, which produces zero velocity even when a triangle sets
 // kStrataSwTrianglePreviousPosition. Every allocation and the palette rebuild are completed
 // before any member or descriptor is changed; a failed call leaves the previous upload live.
    [[nodiscard]] bool set_triangles(std::span<const StrataSwTriangle> triangles,
                                     const Mat4& view_projection = Mat4::identity(),
                                     const Mat4* prev_view_projection = nullptr);

 // Uploads the sampled textures for the visibility raster and resolve and returns their
 // descriptor-array slots in list order. Each call replaces the previous table; slot 0 is
 // reserved for the internal 1x1 fallback. Requires descriptor indexing (the textured
 // raster/resolve permutation); returns false otherwise. Without the textured permutation the
 // raster cannot sample an alpha mask, so every material stays opaque. Call outside
 // begin_frame()/end_frame().
    [[nodiscard]] bool set_textures(std::span<const StrataSwTexture> textures,
                                    std::vector<u32>* slots = nullptr);

 // Uploads the skin palette table used by skinned/WPO triangles. At most
 // kStrataSwMaxSkinPalettes entries are accepted; a larger span is rejected and the previous
 // table stays live. An empty span installs one identity palette and leaves the table empty, so
 // a skinned triangle falls back to its bind pose instead of reading an unbound descriptor.
 // Each palette is padded to kStrataSwMaxSkinBones with identity. Call outside
 // begin_frame()/end_frame(), like set_triangles().
    [[nodiscard]] bool set_skin_palettes(std::span<const StrataSwSkinPalette> palettes);
    [[nodiscard]] u32 skin_palette_count() const { return skin_palette_count_; }
 // True when this pass was created with the per-item compact skin layout.
    [[nodiscard]] bool per_item_skin_records() const { return per_item_skin_records_; }
 // Number of 432-byte skin records behind the current skin binding. In the default layout this
 // is the positional-triangle count (or 1 dummy for a static scene); in the per-item layout it
 // is the number of distinct (item, skin-input) groups, or 0 for a fully static scene.
    [[nodiscard]] u32 skin_record_count() const { return skin_record_count_; }

 // Uploads the material table used by record() and record_gbuffer(): constant factors, UV
 // transform, albedo/normal/ORM/alpha texture slots and the alpha cutoff. An empty span
 // installs one default record so neither the compute nor the fragment binding is null;
 // out-of-range triangle ids then resolve to that default rather than reading outside the
 // table. The table is shared, not duplicated: the visibility raster and the GBuffer resolve
 // read the same records.
    [[nodiscard]] bool set_materials(std::span<const StrataSwMaterial> materials);

 // Bindless-style material index stats (CPU-side mirror of the bounds-checked table lookup in
 // StrataSwRaster.h, recomputed by set_materials() and set_triangles()):
 // * used_material_count() - distinct in-range material ids referenced by triangles
 // * oob_material_fallback_count()- triangles whose material id was at/past the table size and
 // therefore resolved to the default material
 // These are honest host counters, not GPU query results: the GPU shader clamps ids with its own
 // material_count push constant and this pass has no transparent/blended permutation (see the
 // limitation note in StrataSwRaster.h).
    [[nodiscard]] u32 used_material_count() const { return used_material_count_; }
    [[nodiscard]] u32 oob_material_fallback_count() const { return oob_material_fallback_count_; }

 // True when this pass was created with the weighted-blended OIT opt-in.
    [[nodiscard]] bool weighted_blended_oit() const { return oit_enabled_; }
 // Replaces the OIT weight/background configuration for subsequent record() calls without
 // rebuilding pipelines or descriptors (all values are push constants). No-op when opted out.
    void set_oit_config(const StrataSwOitConfig& config) {
 // Both permutations read the same push constants, so either opt-in accepts
 // the configuration. Gating on the weighted opt-in alone would leave the
 // exact-ordering pass unable to change its resolve settings at all.
        if (!oit_enabled_ && !oit_exact_order_) {
            return;
        }
        oit_depth_start_ = config.depth_start;
        oit_exponent_ = config.exponent;
        oit_weight_floor_ = config.weight_floor;
        oit_background_ = config.background;
        oit_invert_alpha_ = config.invert_alpha;
    }
    [[nodiscard]] StrataSwOitConfig oit_config() const {
        return {oit_depth_start_, oit_exponent_, oit_weight_floor_, oit_background_,
                oit_invert_alpha_};
    }
 // Byte size of the per-slot OIT accumulation + target buffers; zero when opted out.
    [[nodiscard]] u64 oit_bytes() const;
 // GPU counters copied by readback(frame, StrataSwOitTarget&); zero until that overload runs.
    [[nodiscard]] u32 oit_accumulated_fragments() const { return oit_fragments_; }
    [[nodiscard]] u32 oit_overflow_saturates() const { return oit_overflows_; }
 // Number of OIT compute dispatches the last record() issued: the accumulation
 // chunks plus the one resolve, for every permutation that opted in. Zero when
 // the counted splat side was empty, which is the whole point of the gate.
    [[nodiscard]] u32 oit_dispatches() const { return oit_dispatches_; }
 // Triangles the last record() counted as able to reach the OIT permutation.
 // Both the accumulation and the resolve are gated on it, mirroring the reference's rule
 // that the two sides of the gate test the same thing.
    [[nodiscard]] u32 oit_splat_triangles() const { return oit_splat_triangles_; }

 // Records clear, depth raster, id raster and resolve for `frame_index`. Leaves a
 // Compute -> All barrier behind so the preview texture or the GBuffer resolve can consume
 // the visibility buffers.
    [[nodiscard]] bool record(rhi::CommandList& commands, u64 frame_index);

 // Records the fullscreen visibility -> GBuffer draw into the currently bound four-target
 // raster pass. The caller owns the GBuffer textures and the pass clear; this call binds the
 // resolve pipeline, sets a positive-height viewport, and writes depth through gl_FragDepth.
 // Requires desc.gbuffer. Empty or unknown visibility pixels discard, leaving the cleared
 // GBuffer values and depth 1.0.
    void record_gbuffer(rhi::CommandList& commands, u32 output_width, u32 output_height,
                        u64 frame_index);

 // Records the fullscreen preview draw. Call from a raster pass whose color target is
 // the frame's final image; `output_width`/`output_height` are the target extent.
    void record_preview(rhi::CommandList& commands, u32 output_width, u32 output_height);

    [[nodiscard]] rhi::Texture* preview_texture(u64 frame_index) const;
    [[nodiscard]] rhi::Texture* preview_texture_for_slot(u32 slot) const;

 // Submits and waits. Decodes the slot's depth/id buffers into the CPU visibility image.
 // `out.stats.triangles` is the submitted count; the pixel keys and cluster ids are exact.
 // `frame_index` must be the value passed to record(): end_frame() advances the device
 // counter, so reading device.frame_index() after it selects the next slot.
    [[nodiscard]] bool readback(u64 frame_index, StrataSwImage& out) const;

 // Opt-in only: submits and waits, then copies the resolved packed RGBA8 target and the two
 // OIT counters for `frame_index`. The existing StrataSwImage readback is untouched; callers
 // that never enable weighted_blended_oit never allocate or read these buffers.
    [[nodiscard]] bool readback(u64 frame_index, StrataSwOitTarget& out) const;

 // Per-slot depth + id buffers, the uploaded 256-byte triangle table (one record per triangle),
 // the compact skin-record table, its u32 side index table, and the palette table currently
 // bound. This is the full visibility-path allocation, not just the targets.
 //
 // Default layout: one 432-byte record per positional triangle (or one never-read dummy when
 // none is positional) and one u32 side-table entry per submitted triangle (one sentinel entry
 // for a fully static scene).
 // Per-item layout: one 432-byte record per distinct (item, skin-input) group; the side table
 // is still one u32 per submitted triangle so the raster can map a triangle to its item record;
 // a fully static scene uploads neither table, so both contributions here are zero. The skin
 // and side descriptors then reuse the already-live triangle buffer — no shader reads either
 // binding for a static triangle, and this keeps every descriptor valid without allocating a
 // dummy record.
    [[nodiscard]] u64 visibility_bytes() const {
 // The OIT allocation is only counted when opted in, so the default value is unchanged.
        return static_cast<u64>(slot_count_) * width_ * height_ * 2u * sizeof(u32) +
               static_cast<u64>(triangle_count_) * sizeof(TriangleRecord) +
               skin_palette_bytes_ + skin_bytes_ + skin_index_bytes_ + oit_bytes();
    }
    [[nodiscard]] u64 preview_bytes() const {
 // Rgba8Unorm preview texture: four bytes per pixel per slot.
        return static_cast<u64>(slot_count_) * width_ * height_ * 4u;
    }

private:
    struct TriangleRecord {
        f32 p0[4]{};
        f32 p1[4]{};
        f32 p2[4]{};
        f32 n0[4]{};
        f32 n1[4]{};
        f32 n2[4]{};
        f32 t0[4]{};
        f32 t1[4]{};
        f32 t2[4]{};
        f32 uv0[4]{};
        f32 uv1[4]{};
        f32 uv2[4]{};
        f32 prev_p0[4]{};
        f32 prev_p1[4]{};
        f32 prev_p2[4]{};
        u32 cluster_id = 0;
        u32 color = 0;
        u32 flags = 0;
        u32 material_id = 0;
    };
    static_assert(sizeof(TriangleRecord) == kStrataSwTriangleRecordBytes,
                  "TriangleRecord must match the shader layout");

 // Per-positional-triangle skin input plus the raster's resolved clip positions. The table is
 // compact: only triangles whose flags say Skinned or WorldPositionOffset own a record, and the
 // u32 side table maps their submission index to this slot. Static triangles keep their
 // existing TriangleRecord bytes and never read this record or the side table, so a static-only
 // scene only allocates one dummy entry.
    struct SkinTriangleRecord {
        Vec4 bind_p[3];
        Vec4 prev_bind_p[3];
        Vec4 joints[3];
        Vec4 weights[3];
        Vec4 wpo;
        Vec4 prev_wpo;
 // Per-corner addition to `wpo` / `prev_wpo`, so the resolve can reconstruct an affine WPO
 // field from the triangle's three deformed corners.
        Vec4 wpo_corner[3];
        Vec4 prev_wpo_corner[3];
 // x current palette, y previous palette, z triangle flags, w reserved.
        u32 meta[4]{};
        Vec4 clip_p[3];
        Vec4 prev_clip_p[3];
    };
    static_assert(sizeof(SkinTriangleRecord) == kStrataSwSkinRecordBytes,
                  "SkinTriangleRecord must match the shader layout");
    static_assert(offsetof(SkinTriangleRecord, prev_bind_p) == 48);
    static_assert(offsetof(SkinTriangleRecord, joints) == 96);
    static_assert(offsetof(SkinTriangleRecord, weights) == 144);
    static_assert(offsetof(SkinTriangleRecord, wpo) == 192);
    static_assert(offsetof(SkinTriangleRecord, prev_wpo) == 208);
    static_assert(offsetof(SkinTriangleRecord, wpo_corner) == 224);
    static_assert(offsetof(SkinTriangleRecord, prev_wpo_corner) == 272);
    static_assert(offsetof(SkinTriangleRecord, meta) == 320);
    static_assert(offsetof(SkinTriangleRecord, clip_p) == 336);
    static_assert(offsetof(SkinTriangleRecord, prev_clip_p) == 384);

    struct Slot {
        std::unique_ptr<rhi::Buffer> depth;
        std::unique_ptr<rhi::Buffer> id;
        std::unique_ptr<rhi::Buffer> stats;
        std::unique_ptr<rhi::DescriptorSet> compute_set;
        std::unique_ptr<rhi::Texture> preview;
        std::unique_ptr<rhi::DescriptorSet> preview_set;
        std::unique_ptr<rhi::DescriptorSet> gbuffer_set;
 // Opt-in weighted-blended OIT resources; null on every slot when the opt-in is off.
        std::unique_ptr<rhi::Buffer> oit_accum;
        std::unique_ptr<rhi::Buffer> oit_target;
        std::unique_ptr<rhi::DescriptorSet> oit_set;
 // Textured accumulation permutation's set, created only when the device hosts the sampled
 // material array and the module was compiled. Null otherwise.
        std::unique_ptr<rhi::DescriptorSet> oit_textured_set;
 // Opt-in exact-ordering permutation's resources: the fragment store, the per-pixel
 // counters and the resolved target (the same word layout the weighted permutation's target
 // uses). Null on every slot when the opt-in is off.
        std::unique_ptr<rhi::Buffer> oit_exact_fragments;
        std::unique_ptr<rhi::Buffer> oit_exact_counters;
        std::unique_ptr<rhi::DescriptorSet> oit_exact_set;
        std::unique_ptr<rhi::DescriptorSet> oit_exact_textured_set;
    };

    [[nodiscard]] bool allocate_slots(const StrataSwPassDesc& desc);
 // Recomputes the bindless material stats from the submitted triangle ids against the live
 // material table size. Called at the end of both set_materials() and set_triangles().
    void update_material_stats();
    void write_compute_set(u32 slot);
    void write_gbuffer_set(u32 slot);
 // No-op when the OIT opt-in is off; otherwise writes the four OIT buffers for `slot`.
    void write_oit_set(u32 slot);
    void write_texture_array(rhi::DescriptorSet& set, u32 binding) const;
 // 16 u32 matching the OitPush block: extent(base,count), params, config, background.
    [[nodiscard]] std::array<u32, 16> build_oit_push(u32 triangle_base, u32 triangle_count) const;
 // Builds the frame matrices + padded palette table into a new buffer without touching any
 // member, so a caller can commit the table only after every allocation succeeds.
    [[nodiscard]] std::unique_ptr<rhi::Buffer>
    build_skin_palette_buffer(std::span<const StrataSwSkinPalette> palettes,
                              const Mat4& view_projection,
                              const Mat4& prev_view_projection) const;
    void write_skin_descriptors();

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> compute_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> preview_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> gbuffer_layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_clear_;
    std::unique_ptr<rhi::Pipeline> pipeline_raster_;
    std::unique_ptr<rhi::Pipeline> pipeline_resolve_;
    std::unique_ptr<rhi::Pipeline> pipeline_preview_;
    std::unique_ptr<rhi::Pipeline> pipeline_gbuffer_;
 // Opt-in weighted-blended OIT pipelines/layout. Null when the opt-in is off, so the base pass
 // creates exactly the same modules as before.
    std::unique_ptr<rhi::DescriptorSetLayout> oit_layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_oit_accum_;
    std::unique_ptr<rhi::Pipeline> pipeline_oit_resolve_;
 // Textured accumulation permutation, created only when the device hosts the sampled material
 // array. Null otherwise, and the base permutation keeps every existing byte.
    std::unique_ptr<rhi::DescriptorSetLayout> oit_textured_layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_oit_accum_textured_;
 // Opt-in exact-ordering permutation: layouts, pipelines and the per-pixel fragment capacity
 // the shader store is sized with. Null when the opt-in is off.
    std::unique_ptr<rhi::DescriptorSetLayout> oit_exact_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> oit_exact_textured_layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_oit_exact_accum_;
    std::unique_ptr<rhi::Pipeline> pipeline_oit_exact_accum_textured_;
    std::unique_ptr<rhi::Pipeline> pipeline_oit_exact_resolve_;
 // Directory the opt-in OIT modules are read from, resolved once at create() so the second
 // permutation reads the same path as the first.
    std::filesystem::path oit_shader_directory_;
 // Directory the opt-in exact-ordering OIT modules are read from, resolved once at create().
    std::filesystem::path oit_exact_shader_directory_;
 // True when the exact-ordering permutation was opted into at create().
    bool oit_exact_order_ = false;
    std::unique_ptr<rhi::Sampler> preview_sampler_;
    std::unique_ptr<rhi::Sampler> texture_sampler_;
    std::unique_ptr<rhi::Texture> texture_fallback_;
    std::vector<std::unique_ptr<rhi::Texture>> gbuffer_textures_;
    bool gbuffer_textured_ = false;
    std::unique_ptr<rhi::Buffer> triangle_buffer_;
    std::unique_ptr<rhi::Buffer> material_buffer_;
    std::unique_ptr<rhi::Buffer> skin_buffer_;
    std::unique_ptr<rhi::Buffer> skin_index_buffer_;
    std::unique_ptr<rhi::Buffer> skin_palette_buffer_;
    std::array<Slot, kStrataSwMaxFrameSlots> slots_;
    std::vector<u32> cluster_ids_;
 // Submitted per-triangle material ids and the bindless table stats derived from them. Kept on
 // the host so set_materials() and set_triangles() can recompute the counters in either order.
    std::vector<u32> triangle_material_ids_;
    u32 used_material_count_ = 0;
    u32 oob_material_fallback_count_ = 0;
    std::vector<StrataSwSkinPalette> skin_palettes_;
    Mat4 skin_view_projection_ = Mat4::identity();
    Mat4 skin_prev_view_projection_ = Mat4::identity();
    u32 skin_palette_count_ = 0;
    u32 skin_record_count_ = 0;
    bool per_item_skin_records_ = false;
    u64 skin_bytes_ = 0;
    u64 skin_index_bytes_ = 0;
    u64 skin_palette_bytes_ = 0;
    u32 slot_count_ = 1;
 // Slot written by the last record(); record_preview() must sample that slot,
 // not the device's current frame index.
    u32 last_record_slot_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
    u32 triangle_count_ = 0;
    u32 material_count_ = 0;
    u32 capacity_ = 0;
    u32 resolve_mode_ = kStrataSwResolveTriangles;

 // Opt-in OIT state. All scalars are seeded from the desc at create() and updated by
 // set_oit_config(); they feed push constants only, never descriptor or pipeline rebuilds.
    bool oit_enabled_ = false;
    bool oit_backface_cull_ = true;
    f32 oit_depth_start_ = 0.05f;
    f32 oit_exponent_ = 2.0f;
    f32 oit_weight_floor_ = 1.0f / 255.0f;
    Vec4 oit_background_{0.0f, 0.0f, 0.0f, 0.0f};
 // Opt-in alpha inversion for the translucency composite

 // 1 - alpha and its RGB is left unchanged. Push-constant flag bit 1 of
 // build_oit_push()'s params word, so the descriptor and pipeline layouts are
 // untouched.
    bool oit_invert_alpha_ = false;
    mutable u32 oit_fragments_ = 0;
    mutable u32 oit_overflows_ = 0;
 // OIT dispatch accounting for the last record(), and whether that record
 // issued no OIT dispatch at all (nothing splats). The readback overload uses
 // the latter to produce the background result the skipped resolve would have
 // produced, without a device copy.
    mutable u32 oit_dispatches_ = 0;
    mutable u32 oit_splat_triangles_ = 0;
    mutable bool oit_skipped_ = false;
};

} // namespace whale::renderer::strata
