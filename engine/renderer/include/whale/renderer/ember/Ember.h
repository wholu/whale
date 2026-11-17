#pragma once

#include "whale/core/Config.h"
#include "whale/asset/CookedMesh.h"
#include "whale/ember/GpuParticle.h"
#include "whale/ember/MeshSdf.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer {

// Authoring input for one GPU emitter instance. The asset is baked into the
// renderer's immutable emitter block; the transform is applied at spawn.
struct EmberInstance {
    particles::EmitterAsset asset{};
    Mat4 transform = Mat4::identity();
    u64 seed = 1;
    ember::RenderKind render_kind = ember::RenderKind::Sprite;
    ember::CollisionMode collision = ember::CollisionMode::None;
    // Optional local-space mesh SDF used by CollisionMode::SdfMesh. The pointer
    // must outlive set_emitters(); the renderer uploads one immutable volume
    // entry per emitter and never re-uploads it per frame.
    const ember::MeshSdfVolume* sdf_mesh = nullptr;
    // Opt-in flat sparse narrow band paired with `sdf_mesh`. Uploaded only when
    // EmberSettings::sdf_narrow_band is true; the dense 64^3 bytes never depend
    // on it. The pointer must outlive set_emitters().
    const ember::MeshSdfNarrowBand* sdf_narrow_band = nullptr;
    // Opt-in GPU narrow-band build (EmberSettings::sdf_narrow_band_gpu_build):

    // flag is on AND `sdf_narrow_band` is null, so a caller that authors a band
    // keeps authoring it and nothing changes by default. The pointer must
    // outlive set_emitters().
    const asset::CookedMesh* sdf_source_mesh = nullptr;
    // Parameters for that build, including the band width and its unit. Ignored
    // when a band is authored directly.
    ember::MeshSdfNarrowBandParams sdf_narrow_params{};
    // Parameters for the opt-in GPU dense-volume build: resolution, band (the
    // out-of-band sentinel is `band_voxels * voxel_size`) and padding. Ignored when
    // a volume is authored directly.
    ember::MeshSdfParams sdf_volume_params{};
    f32 plane_y = 0.0f;
    f32 restitution = 0.35f;
    // Tangential velocity retained after a plane/SDF/depth bounce: 0 is
    // frictionless, 1 stops the tangent component. Clamped by the simulator.
    f32 friction = 0.0f;
    // Curl-noise flow field: velocity force added each step, advecting particles
    // through a divergence-free turbulent field (include/particle_flow.glsl).
    // strength 0 (default) disables the force entirely, keeping the pre-flow
    // integration byte-identical. scale is metres per noise feature; the field
    // seed derives from the instance seed.
    f32 flow_strength = 0.0f;
    f32 flow_scale = 1.0f;
    f32 light_intensity = 1.0f;
    f32 trail_width = 0.04f;
    f32 soft_distance = 0.35f;
    u32 light_budget = 64;
    u32 priority = 0;
    // v2: GPU-side sort mode and per-emitter flags. Defaults match GpuEmitterDesc
    // so existing instances produce byte-identical emitter blocks.
    u32 sort_mode = 1;
    u32 flags = 0;
    // Lit sprite weight in [0, 1] and additive emissive mix. Both default to 0,
    // which reproduces the unlit sprite output exactly.
    f32 lit_weight = 0.0f;
    f32 emissive = 0.0f;
};

// Scene lighting bound to the lit sprite permutation. `ibl` is the standard
// set-2 split-sum set (irradiance, prefiltered, LUT); `shadow` is the active
// receiver set (CSM or Umbra) for the frame being submitted.
struct EmberLightingResources {
    const rhi::DescriptorSet* ibl = nullptr;
    const rhi::DescriptorSet* shadow = nullptr;
    bool umbra = false;
    bool shadows = true;
    bool ibl_enabled = true;
    bool valid() const { return ibl != nullptr && shadow != nullptr; }
};

struct EmberSettings {
    bool enabled = false;
    // 1 = sort-order visualisation, 2 = overdraw visualisation,
    // 3 = shadow-factor visualisation (lit sprite permutation).
    u32 debug_view = 0;
    // Global multiplier for sprite sizes; useful for budget experiments.
    f32 size_scale = 1.0f;
    // Hard cap for additive light draws across all emitters.
    u32 light_budget = 64;
    // Opt-in lit sprite permutation. When false the original unlit shader and
    // descriptor layout are used, so `--ember` output is unchanged.
    bool lighting = false;
    // v2 opt-in: render sprites with an opaque permutation (no alpha blending).
    // Intended for the opaque/unsorted render matrix; defaults to the blended
    // path so existing captures stay byte-identical.
    bool opaque_sprites = false;
    // v3 opt-in: upload the CPU flat sparse narrow band into bindings 15/16.
    // Off by default so the dense 64^3 SDF path stays byte-for-byte identical.
    // in Whale
    // style. Honest limit: this is an upload of a CPU-packed flat sparse band;
    // a GPU BUILDER / dirty-volume recook (ray query / build=true) stays open.
    bool sdf_narrow_band = false;
    // Opt-in GPU narrow-band build. When this AND sdf_narrow_band are true, an
    // emitter instance that supplies `sdf_source_mesh` and no authored band gets
    // its band built on the device (distances, signs, errors and normals), read
    // back, sorted by the band's packed key and uploaded through the same packing
    // path as an authored band. Off by default, so a caller that authors a band
    // and a caller that asks for a GPU build both produce the shipped bytes; a
    // device with no compute support refuses the build and keeps the caller's
    // (null) band, which uploads as an empty band rather than failing.
    bool sdf_narrow_band_gpu_build = false;
    // Opt-in GPU dense-volume build. When this is on AND the emitter supplies
    // `sdf_source_mesh` with no authored `sdf_mesh`, the pass derives the volume
    // grid on the host (the same rule the CPU builder uses) and builds the dense
    // f32 grid on the device, so the opaque collision volume is device-produced
    // too. Off by default, so a caller that authors a volume keeps authoring it
    // and every existing byte is unchanged; a device with no compute support
    // refuses the build rather than failing the pass.
    bool sdf_dense_volume_gpu_build = false;
};

// --- Bounded sparse narrow-band GPU contract --------------------------------
//
// read as a read-only contract reference
// and. These mirrors are additive: the dense SDF
// descriptor block and its content hash are never modified by this upload.
// The band is packed ONCE in set_emitters(); it is not rebuilt or cooked on the
// GPU. GPU BUILDER / dirty-volume recook remains an open gap (it would require
// ray query and build=true, which this path deliberately does not use).
//
// std430 header (144 bytes): one per emitter, indexed like the dense volumes.
struct GpuMeshSdfNarrowHeader {
    Mat4 world_to_local{};   // world -> mesh local, copied from the dense entry
    Vec4 bounds_min{};       // xyz = bounds min, w = dims.x
    Vec4 voxel{};            // xyz = voxel size, w = dims.z
    Vec4 params{};           // x = max_distance sentinel, y = 1 when live, z = dims.y, w = base error
    u32 ranges[4]{};         // x = key word offset, y = key count, z = record word offset, w = record count
    u32 content_hash[4]{};   // x/y = content_hash low/high, z/w = reserved
};
static_assert(sizeof(GpuMeshSdfNarrowHeader) == 144, "GpuMeshSdfNarrowHeader must match std430");
// Two u32 words per table key: compact 18-bit key (6 bits/axis, resolution <= 64)
// followed by the record index into the packed record array.
struct GpuMeshSdfNarrowKey {
    u32 key = 0;
    u32 record = 0;
};
static_assert(sizeof(GpuMeshSdfNarrowKey) == 8, "GpuMeshSdfNarrowKey must match std430");
// 12 u32 words per record: coord.xyz+pad, distance+error+pad+pad, normal.xyz+pad.
struct GpuMeshSdfNarrowRecord {
    u32 coord[4]{};
    Vec4 distance_error{}; // x = signed distance, y = conservative error bound
    Vec4 normal{};         // xyz = unit normal at the voxel centre
};
static_assert(sizeof(GpuMeshSdfNarrowRecord) == 48, "GpuMeshSdfNarrowRecord must match std430");

struct EmberSdfNarrowGpuStats {
    u32 uploaded_voxels = 0; // stored voxels actually resident after both clamps
    u32 dispatch_groups = 0; // sample dispatch groups, always >= 1
    u32 key_count = 0;
    u32 record_count = 0;
    u64 payload_bytes = 0;   // sized to stored voxels, never dims^2
    bool enabled = false;
    bool clamped = false;    // budget or workgroup clamp truncated the band
    // Bands the device built this set_emitters() call, when the opt-in GPU build
    // path ran. Zero when every band was authored by the caller.
    u32 gpu_built_bands = 0;
};

// Debug buffers for the device-side sampler probe (test-only accessor).
struct EmberSdfNarrowGpuBuffers {
    rhi::Buffer* headers = nullptr;  // binding 15
    rhi::Buffer* payload = nullptr;  // binding 16
    u64 header_bytes = 0;
    u64 payload_bytes = 0;
};

struct EmberFrameStats {
    u32 alive = 0;
    u32 slots = 0;
    u64 spawned = 0;
    u64 killed = 0;
    // Spawn requests rejected by the GPU emitter this frame (counter buffer).
    u64 dropped = 0;
    u32 sprite_draws = 0;
    u32 mesh_draws = 0;
    u32 ribbon_draws = 0;
    u32 light_draws = 0;
    // Sort network size and dispatch count for the last recorded frame. The
    // bitonic network costs bitonic_stage_count(sort_capacity) dispatches; the
    // remaining dispatches are reset, clear, spawn, update, finalize and args.
    u32 sort_capacity = 0;
    u32 sort_stages = 0;
    u32 dispatch_count = 0;
    // Uploaded mesh-SDF volume entries and their f32 voxel footprint. One entry
    // per emitter; entries may share a data range when the source volume is
    // reused, so `sdf_voxels` is the total resident data, not the sum of LODs.
    u32 sdf_volumes = 0;
    u32 sdf_voxels = 0;
    u64 sdf_bytes = 0;
    // Opt-in sparse band introspection; zero/false when the opt-in is off.
    u32 sdf_narrow_voxels = 0;
    u32 sdf_narrow_groups = 0;
    bool sdf_narrow_clamped = false;
    f32 overdraw = 0.0f;
    bool gpu_path = false;
    f32 cpu_sim_ms = 0.0f;
};

// Host-upload guard for the sun direction passed to EmberPass::update(). A zero, near-zero or
// non-finite vector falls back to +Y, so the particle frame block never carries NaN. Exposed for
// the regression test.
[[nodiscard]] Vec3 ember_sun_direction(const Vec3& direction);

// GPU particle pipeline: deterministic CPU emitter state machine, compute
// spawn/update in ping-pong storage buffers, bitonic depth sort, indirect draw
// argument generation, and sprite/mesh/ribbon/light raster passes with manual
// depth testing and soft depth fade. Falls back to the CPU reference simulator
// and a staging upload when the device has no compute support.
class EmberPass {
public:
    // Maximum RHI frames in flight. The active count comes from Device::frames_in_flight() at
    // create(); the per-slot buffers are allocated for that prefix only.
    static constexpr u32 kMaxFramesInFlight = 3;
    static constexpr u32 kMaxEmitters = ember::kMaxEmitters;

    EmberPass();
    ~EmberPass();

    EmberPass(const EmberPass&) = delete;
    EmberPass& operator=(const EmberPass&) = delete;
    EmberPass(EmberPass&&) = delete;
    EmberPass& operator=(EmberPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              std::string* error = nullptr);
    void destroy();

    [[nodiscard]] bool valid() const { return render_pipeline_[0] != nullptr; }
    [[nodiscard]] bool gpu_path() const { return compute_path_; }
    [[nodiscard]] u32 slot_count() const noexcept { return slot_count_; }
    [[nodiscard]] u32 sort_capacity() const noexcept { return sort_capacity_; }

    // Bounded sparse-band contract. The workgroup cap is applied twice: the
    // uploaded voxel count is bounded by kMeshSdfMaxTotalVoxels AND by
    // max_compute_workgroup_counts[2]; the dispatch group count is clamped to
    // the same device limit and never drops below one.
    static constexpr u32 kSdfNarrowWorkgroup = 64u;
    [[nodiscard]] static u64 clamp_sdf_narrow_voxels(u64 stored_voxels, u32 max_groups) noexcept;
    [[nodiscard]] static u32 clamp_sdf_narrow_groups(u64 stored_voxels, u32 max_groups) noexcept;
    [[nodiscard]] const EmberSdfNarrowGpuStats& sdf_narrow_stats() const noexcept { return sdf_narrow_stats_; }
    [[nodiscard]] const std::vector<GpuMeshSdfNarrowHeader>& sdf_narrow_headers() const noexcept {
        return narrow_headers_;
    }
    [[nodiscard]] const std::vector<u8>& sdf_narrow_payload() const noexcept { return narrow_payload_; }
    // Device buffers bound to bindings 15/16, for the sampler parity probe.
    [[nodiscard]] bool debug_narrow_band_buffers(EmberSdfNarrowGpuBuffers& out) const noexcept;
    // Dense volumes the device built during the last set_emitters() call, in emitter
    // order. Empty when the opt-in is off or nothing was built. Introspection only:
    // the upload path packs them exactly like an authored volume.
    [[nodiscard]] const std::vector<ember::MeshSdfVolume>& debug_dense_volumes() const noexcept {
        return owned_dense_volumes_;
    }

    // Rebuilds the emitter block and all particle buffers. Call while the device
    // is idle (startup or hot reload). Returns false on allocation failure.
    [[nodiscard]] bool set_emitters(rhi::Device& device, std::span<const EmberInstance> instances,
                                    std::string* error = nullptr);

    // Dirty-volume recook: marks one emitter's mesh-SDF state for a rebuild. Call
    // it after the caller updates the mesh/ranges the instance points at (a moving
    // or deforming source), then call recook_dirty_sdf_volumes(). The particle
    // buffers, the emitter block and every other emitter's upload are untouched, so
    // a moving collider no longer forces a full set_emitters() rebuild (which
    // reallocates and re-seeds particle state). Only valid after set_emitters().
    // Requires EmberInstance::sdf_source_mesh for the emitters that are marked, and
    // picks the producer from EmberSettings: the device producers when their opt-in
    // is on, the CPU builder otherwise.
    void mark_sdf_dirty(u32 emitter_index) noexcept;

    // Rebuilds the mesh-SDF state of every emitter marked by mark_sdf_dirty() and
    // re-uploads it. Returns false when nothing is valid or a build/upload fails;
    // an emitter with no source mesh keeps its previous volume. The dirty set is
    // cleared on success, and the counters report what was rebuilt.
    [[nodiscard]] bool recook_dirty_sdf_volumes(rhi::Device& device, std::string* error = nullptr);
    // Emitters currently marked dirty.
    [[nodiscard]] u32 dirty_sdf_count() const noexcept { return dirty_sdf_count_; }
    // Emitters rebuilt by the last successful recook_dirty_sdf_volumes() call.
    [[nodiscard]] u32 last_recook_count() const noexcept { return last_recook_count_; }
    // Bytes and ranges the last mesh-SDF upload copied, so a caller (or a test) can
    // measure the recoke's cost rather than take the claim on trust.
    [[nodiscard]] u64 last_sdf_upload_bytes() const noexcept { return last_sdf_upload_bytes_; }
    [[nodiscard]] u32 last_sdf_upload_ranges() const noexcept { return last_sdf_upload_ranges_; }
    // Voxels the last recoke's dirty box covered. Zero when the recoke detected a
    // source that had not moved since the last build and recomputed nothing, so a
    // caller can measure that rather than assume it.
    [[nodiscard]] u64 last_recook_box_voxels() const noexcept { return last_recook_box_voxels_; }

    [[nodiscard]] bool build_dense_volume_gpu(rhi::Device& device, const asset::CookedMesh& mesh,
                                              const ember::MeshSdfParams& params,
                                              ember::MeshSdfVolume& out,
                                              std::string* error) const;
    // Opt-in GPU dirty-volume update: recomputes only the [dirty_min, dirty_max]
    // sub-box of an existing volume in place, on the device, leaving every other
    // voxel's words alone. The math per voxel is the same as the dense build (the
    // one shader module serves both modes), so the updated words are identical to
    // a full rebuild of that sub-box. Opt-in by call: nothing changes until a
    // caller passes a non-empty dirty box.
    [[nodiscard]] bool update_dense_volume_gpu(
        rhi::Device& device, const asset::CookedMesh& mesh, const ember::MeshSdfParams& params,
        const std::array<u32, 3>& dirty_min, const std::array<u32, 3>& dirty_max,
        ember::MeshSdfVolume& in_out, std::string* error) const;
    // Voxels the last update_dense_volume_gpu() call recomputed, so a caller (or a
    // test) can measure the win rather than take the claim on trust.
    [[nodiscard]] u64 last_dirty_update_voxels() const noexcept {
        return last_dirty_update_voxels_;
    }

    // Advances the fixed-step clock and records spawn plans for this frame.
    // `view` is the unjittered camera used for sorting, depth collision, and
    // soft fade. Call once per frame before add_to_graph().
    void update(rhi::Device& device, f32 delta, const ember::GpuFrameView& view, const Vec3& sun_direction,
                f32 sun_intensity, f32 exposure, const Vec3& sun_color = Vec3{1.0f, 1.0f, 1.0f});

    // Binds the scene lighting for the current frame. Call after update() and
    // before add_to_graph(); the descriptor sets must outlive the recorded pass.
    void set_lighting(const EmberLightingResources& lighting);

    // Adds the simulation compute pass and the indirect raster pass. `hdr` is the
    // lit scene color; `depth` is the opaque depth buffer sampled for manual
    // depth tests, collision, and soft particles.
    void add_to_graph(FrameGraph& graph, TextureHandle hdr, TextureHandle depth,
                      TextureHandle after = FrameGraph::kInvalid);

    [[nodiscard]] EmberFrameStats stats(const ember::GpuFrameView& view) const;

    // Test/debug: reads back the CPU reference buffer after the next update.
    [[nodiscard]] const ember::GpuParticleSim* cpu_sim() const { return compute_path_ ? nullptr : &cpu_sim_; }

    // Debug/test: copies the GPU particle state of the current frame slot into
    // a staging buffer and reads it back. Synchronous; intended for fixtures,
    // not the render loop. Returns false when the GPU path is inactive.
    [[nodiscard]] bool debug_readback_particles(rhi::Device& device, std::vector<ember::GpuParticle>& out,
                                                std::string* error = nullptr);
    // Seeds the GPU state of the current slot from CPU data for device-side
    // parity fixtures. Synchronous; the count must not exceed the slot count.
    [[nodiscard]] bool debug_seed_particles(rhi::Device& device,
                                            std::span<const ember::GpuParticle> particles,
                                            std::string* error = nullptr);
    // Reads the raw GPU counter buffer of the current slot (no one-frame lag).
    [[nodiscard]] bool debug_read_counters(rhi::Device& device, u32& killed, u32& dropped);
    // Reads one baked GPU emitter description (for wiring tests).
    [[nodiscard]] bool debug_read_emitter_desc(u32 index, ember::GpuEmitterDesc& out);
    // Advances the GPU simulation without a frame graph, for device-side parity
    // fixtures. Combines update() with an immediate simulation submission.
    [[nodiscard]] bool debug_step(rhi::Device& device, f32 delta, const ember::GpuFrameView& view,
                                  const Vec3& sun_direction, f32 sun_intensity, f32 exposure);

    void set_settings(const EmberSettings& settings) { settings_ = settings; }
    [[nodiscard]] const EmberSettings& settings() const noexcept { return settings_; }
    // True when the opt-in opaque sprite permutation was compiled.
    [[nodiscard]] bool opaque_sprite_pipeline_ready() const noexcept {
        return opaque_sprite_pipeline_ != nullptr;
    }

private:
    struct FrameResources {
        std::unique_ptr<rhi::Buffer> uniforms;
        std::unique_ptr<rhi::Buffer> lighting;
        std::unique_ptr<rhi::Buffer> state[2];
        std::unique_ptr<rhi::Buffer> keys[2];
        std::unique_ptr<rhi::Buffer> counters;
        std::unique_ptr<rhi::Buffer> args;
        std::unique_ptr<rhi::Buffer> lists[4];
        std::unique_ptr<rhi::Buffer> staging;
        // Debug readback of the particle state buffer (GPU path only).
        std::unique_ptr<rhi::Buffer> readback;
        u64 staging_state_offset = 0;
        u64 staging_list_offset = 0;
        u64 staging_args_offset = 0;
        std::unique_ptr<rhi::DescriptorSet> sim_set;
        // One set per source parity: binding 4 reads keys[parity], binding 5 writes the other.
        std::unique_ptr<rhi::DescriptorSet> sort_set[2];
        std::unique_ptr<rhi::DescriptorSet> finalize_set[2][2];
        std::unique_ptr<rhi::DescriptorSet> render_set[2];
        std::vector<u8> upload;
        u32 current_state = 0;
        u32 final_sorted = 0;
        u32 last_alive = 0;
        u32 last_killed = 0;
        u32 last_dropped = 0;
        std::array<u32, 4> last_counts{};
        bool counters_valid = false;
        bool upload_pending = false;
        std::array<u32, 4> cpu_counts{};
    };
    struct EmitterSlot {
        ember::GpuEmitterDesc desc{};
        ember::GpuEmitterState state{};
    };

    void destroy_buffers();
    [[nodiscard]] bool create_buffers(rhi::Device& device, std::string* error);
    // Packs and uploads the mesh-SDF state (dense volume table, its shared data
    // array and the opt-in narrow band) from the current emitter list. Both
    // set_emitters() and the dirty-volume recook call this, so a recoke rebuilds
    // only these resources and never reallocates the particle buffers.
    [[nodiscard]] bool upload_sdf_state(rhi::Device& device, std::string* error,
                                        bool patch_only = false);
    // Uploads freshly packed mesh-SDF state. `full` reallocates the four buffers;
    // otherwise only the ranges that differ from the mirrors of the last upload are
    // copied, and a size the current buffers cannot hold reallocates anyway. The
    // device buffers cannot be written from the host, so the patch is one staged
    // copy per changed range in a single immediate submission - which makes a recoke
    // proportional to what moved rather than to the total resident voxels.
    [[nodiscard]] bool commit_sdf_upload(
        rhi::Device& device, std::string* error, bool full,
        const std::vector<ember::GpuMeshSdfVolume>& entries, const std::vector<f32>& data,
        const std::vector<GpuMeshSdfNarrowHeader>& band_headers,
        const std::vector<u8>& band_payload, u64 entry_bytes, u64 data_bytes,
        u64 band_header_bytes, u64 band_payload_bytes);
    // Opt-in GPU narrow-band build (EmberSettings::sdf_narrow_band_gpu_build).
    // Dispatches the shipping shaders/glsl/mesh_sdf_narrow_build.comp module over
    // the dense grid, compact-appends the band, reads it back, sorts it by the
    // band's packed key and refreshes the content hash, so the result is
    // indistinguishable from an authored band to the upload path.
    [[nodiscard]] bool build_narrow_band_gpu(rhi::Device& device, const asset::CookedMesh& mesh,
                                             const ember::MeshSdfNarrowBandParams& params,
                                             ember::MeshSdfNarrowBand& out, std::string* error) const;
    // Opt-in GPU dense-volume build (EmberSettings::sdf_dense_volume_gpu_build).
    // Dispatches the shipping shaders/glsl/mesh_sdf_dense_build.comp module, one
    // invocation per voxel, and reads the f32 grid back into a MeshSdfVolume whose
    // content hash is recomputed by the shared rule, so the result is
    // indistinguishable from an authored volume to the upload path.
    void build_step_plans(f32 delta, const ember::GpuFrameView& view);
    void record_simulation(rhi::CommandList& commands, FrameResources& frame);
    void record_render(rhi::CommandList& commands, FrameResources& frame);
    void upload_cpu_state(rhi::CommandList& commands, FrameResources& frame);

    rhi::Device* device_ = nullptr;
    std::filesystem::path shader_directory_{};
    EmberSettings settings_{};

    std::vector<EmberInstance> instances_;
    std::vector<EmitterSlot> emitters_;
    std::vector<ember::GpuStepPlan> plans_;
    ember::GpuParticleSim cpu_sim_;
    ember::GpuParticleStats cpu_stats_{};
    ember::GpuFrameView last_view_{};
    f32 advance_accumulator_ = 0.0f;
    u32 slot_count_ = 0;
    // Per-frame ring depth; set from Device::frames_in_flight() by create().
    u32 frame_slots_ = 2;
    u32 sort_capacity_ = 0;
    bool compute_path_ = false;

    // Emitter block: 8 tightly packed descriptors.
    std::unique_ptr<rhi::Buffer> emitter_buffer_;
    // Mesh-SDF descriptors (one per emitter) and the shared f32 voxel array.
    std::unique_ptr<rhi::Buffer> sdf_volumes_buffer_;
    std::unique_ptr<rhi::Buffer> sdf_data_buffer_;
    u64 sdf_volume_bytes_ = 0;
    u64 sdf_data_bytes_ = 0;
    u32 sdf_volume_count_ = 0;
    u32 sdf_voxel_count_ = 0;
    // Opt-in sparse narrow band: headers (binding 15) and packed keys/records
    // (binding 16). CPU mirrors are kept for introspection and test dedup checks.
    std::unique_ptr<rhi::Buffer> sdf_narrow_headers_buffer_;
    std::unique_ptr<rhi::Buffer> sdf_narrow_payload_buffer_;
    u64 sdf_narrow_headers_bytes_ = 0;
    u64 sdf_narrow_payload_bytes_ = 0;
    EmberSdfNarrowGpuStats sdf_narrow_stats_{};
    std::vector<GpuMeshSdfNarrowHeader> narrow_headers_;
    std::vector<u8> narrow_payload_;
    // Bands the device built for this set_emitters() call. They live here, not in
    // the caller's instances, because set_emitters() uploads them and the caller
    // never has to author or keep them.
    std::vector<ember::MeshSdfNarrowBand> owned_narrow_bands_;
    // Voxels the last dirty-box update recomputed; 0 when the last was a full build.
    // Mutable because it is a diagnostic counter written from the const producers.
    mutable u64 last_dirty_update_voxels_ = 0;

// Dense volumes the device built for this set_emitters() call, for the same
    // reason: set_emitters() uploads them and the caller never authors or keeps
    // them. Null `EmberInstance::sdf_mesh` entries are served from here. The
    // recook path replaces entries in place, so an emitter keeps its volume slot.
    std::vector<ember::MeshSdfVolume> owned_dense_volumes_;
    // Positions the last successful mesh-SDF build or update used, per emitter, so
    // the recoke can narrow its dirty box to the triangles that actually moved
    // instead of re-voxelising everything the mesh's AABB covers. The snapshot is
    // taken after every successful build/update, so a mesh that deforms only part
    // of itself keeps updating only that part forever. Empty (or a mismatched
    // vertex count, e.g. a re-authored mesh) falls back to the whole-AABB box.
    //

    // (AVBOIT gates its work on what will actually splat)
    // and for the mesh-SDF recoke. A voxel whose stored word cannot
    // change is not recomputed. No code was copied and no resources/ file read.
    std::vector<std::vector<Vec3>> sdf_snapshot_positions_;
    // Voxels the last recoke's narrowed dirty box covered, for measurement: zero
    // when the last recoke did not narrow (no snapshot, or a full rebuild).
    u64 last_recook_box_voxels_ = 0;
    // Emitters whose mesh-SDF state needs a rebuild. Index-matched to the emitter
    // list; only the recook path sets and clears it.
    std::array<bool, kMaxEmitters> dirty_sdf_{};
    u32 dirty_sdf_count_ = 0u;
    u32 last_recook_count_ = 0u;
    // CPU mirrors of what the mesh-SDF upload last wrote. The dirty-volume recoke
    // diffs the freshly packed state against these and re-uploads only the ranges
    // that actually changed, so a recoke is proportional to the moved emitter's
    // data rather than to the total resident voxels.
    std::vector<f32> uploaded_sdf_data_;
    std::vector<ember::GpuMeshSdfVolume> uploaded_sdf_entries_;
    std::vector<u8> uploaded_narrow_headers_;
    std::vector<u8> uploaded_narrow_payload_;
    // Diagnostics for the last mesh-SDF upload: bytes copied and the number of
    // ranges they were copied in.
    u64 last_sdf_upload_bytes_ = 0;
    u32 last_sdf_upload_ranges_ = 0;
    // Bytes the current mesh-SDF buffers were allocated with; a recoke that needs
    // more than this falls back to a full reallocation.
    u64 sdf_data_allocated_bytes_ = 0;
    u64 sdf_entries_allocated_bytes_ = 0;
    u64 sdf_narrow_headers_allocated_bytes_ = 0;
    u64 sdf_narrow_payload_allocated_bytes_ = 0;

    std::array<FrameResources, kMaxFramesInFlight> frames_;
    std::array<EmberLightingResources, kMaxFramesInFlight> lighting_{};

    std::unique_ptr<rhi::DescriptorSetLayout> sim_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> render_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> ibl_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> empty_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> shadow_csm_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> shadow_umbra_layout_;
    std::unique_ptr<rhi::Sampler> depth_sampler_;
    std::unique_ptr<rhi::Texture> dummy_depth_;

    std::unique_ptr<rhi::Pipeline> spawn_pipeline_;
    std::unique_ptr<rhi::Pipeline> update_pipeline_;
    std::unique_ptr<rhi::Pipeline> clear_pipeline_;
    std::unique_ptr<rhi::Pipeline> reset_pipeline_;
    std::unique_ptr<rhi::Pipeline> sort_pipeline_;
    std::unique_ptr<rhi::Pipeline> finalize_pipeline_;
    std::unique_ptr<rhi::Pipeline> args_pipeline_;
    std::unique_ptr<rhi::Pipeline> render_pipeline_[4];
    // Opaque sprite permutation, created only when settings_.opaque_sprites is set.
    std::unique_ptr<rhi::Pipeline> opaque_sprite_pipeline_;
    // Lit sprite permutation: [0] CSM receiver, [1] Umbra receiver.
    std::unique_ptr<rhi::Pipeline> sprite_lit_pipeline_[2];
};

} // namespace whale::renderer
