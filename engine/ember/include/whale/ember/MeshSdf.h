#pragma once

#include <span>
#include <vector>

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

namespace whale::asset {
struct CookedMesh;
}

namespace whale::ember {

// A deterministic, bounded signed-distance volume built from a triangle mesh
// in the mesh's local space. The volume stores f32 distances on a cubic grid
// of voxel centres; values beyond `band_voxels` from the surface are clamped to
// +/-max_distance. It is intentionally CPU-only: the renderer uploads one
// immutable copy per emitter and re-uses it until the source mesh changes.
inline constexpr u32 kMeshSdfMaxResolution = 64u;
inline constexpr u64 kMeshSdfMaxVoxels = static_cast<u64>(kMeshSdfMaxResolution) *
                                        kMeshSdfMaxResolution * kMeshSdfMaxResolution;
// The emitter block is capped at eight volumes, so the total upload budget is
// eight 64^3 volumes (8 MiB of f32 data plus descriptors).
inline constexpr u32 kMeshSdfMaxVolumes = 8u;
inline constexpr u64 kMeshSdfMaxTotalVoxels = kMeshSdfMaxVoxels * kMeshSdfMaxVolumes;

enum class MeshSdfStatus : u32 {
    Ok = 0,
    EmptyMesh = 1,
    TooManyVoxels = 2,
    NonFiniteInput = 3,
    InvalidResolution = 4,
    InvalidIndex = 5,
    DegenerateGrid = 6, // checked mode: a finite error bound could not be formed from the grid
};

// `resolution` is the number of samples per axis (the grid is cubic).
// `max_voxels` is a hard allocation cap checked before any data is written.
// `band_voxels` is the distance clamp in voxel units. `padding` expands the
// mesh AABB by that fraction of its largest extent so the surface is never on
// the volume boundary.
struct MeshSdfParams {
    u32 resolution = kMeshSdfMaxResolution;
    u64 max_voxels = kMeshSdfMaxVoxels;
    f32 band_voxels = 3.0f;
    f32 padding = 0.05f;
};

struct MeshSdfVolume {
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 voxel_size{};
    u32 dims[3]{};
    f32 max_distance = 0.0f;
    u64 content_hash = 0;
    std::vector<f32> data;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] usize voxel_count() const noexcept;
    [[nodiscard]] Vec3 bounds_center() const noexcept;

 // Trilinear sample in local space. Outside the padded bounds, or when the
 // volume is invalid, returns +max_distance so no collision is reported.
    [[nodiscard]] f32 sample_local(const Vec3& point) const noexcept;
 // Central difference of sample_local; zero for a flat or invalid volume.
    [[nodiscard]] Vec3 gradient_local(const Vec3& point) const noexcept;
};

// --- Opt-in conservative narrow band ---------------------------------------
//


// reference. Whale re-derives the conservative "distance plus error bound"
// idea with a UNIFORM cell-diagonal error bound (half the diagonal of one
// voxel). This is not a copied implementation: no the reference narrow-band allocation,
// sparse page table or mesh-tile build participates here.
//
// The bound guarantees the true surface lies within [d - err, d + err] of the
// stored distance d. Collision must use d - err (never raw d), so a particle
// cannot cross a wall that is thinner than one voxel between two samples.
//
// Convention for open meshes: the winding sign is undefined, so the distance is
// treated as an unsigned magnitude. Reliability comes from the error bound,
// NOT from an exact inside/outside classification. Do not claim inside/outside
// for an open mesh.
struct MeshSdfErrorField {
    f32 uniform_error = 0.0f;  // half the diagonal of one voxel cell (>0, finite)
    f32 max_distance = 0.0f;   // out-of-band sentinel; mirrors MeshSdfVolume::max_distance
    u32 dims[3]{};
 // Per-voxel bound: `uniform_error` in-band, `max_distance` out-of-band.
    std::vector<f32> data;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] usize voxel_count() const noexcept;
};

// The interval [distance_minus_error, distance_plus_error] that brackets the
// true surface. Out-of-band voxels return the max-distance sentinel in BOTH
// fields so the error subtraction never manufactures a false collision at the
// edge of the narrow band.
struct MeshSdfConservativeSample {
    f32 distance_minus_error = 0.0f;
    f32 distance_plus_error = 0.0f;
};

// Sign choice: winding number. A voxel is inside when |sum of signed solid
// angles| exceeds 2*pi, so shared edges and vertices cannot double-count the
// way a single ray can. Degenerate triangles contribute zero and are ignored.
// The distance itself is the exact point-triangle distance for voxels inside
// the band and the clamped band value outside it.
[[nodiscard]] MeshSdfVolume build_mesh_sdf(const asset::CookedMesh& mesh,
                                           const MeshSdfParams& params = {},
                                           MeshSdfStatus* status = nullptr);
[[nodiscard]] MeshSdfVolume build_mesh_sdf(std::span<const Vec3> positions,
                                           std::span<const u32> indices,
                                           const MeshSdfParams& params = {},
                                           MeshSdfStatus* status = nullptr);
// Opt-in checked build. Produces the SAME volume bytes and content_hash as
// build_mesh_sdf and additionally fills `out_error` with a per-voxel bound
// derived from the grid cell size (half diagonal). When `out_error` is null
// this is byte-for-byte the dense path. Non-finite or degenerate inputs are
// rejected through `status` and neither output is written on failure.
[[nodiscard]] MeshSdfVolume build_mesh_sdf_checked(const asset::CookedMesh& mesh,
                                                   const MeshSdfParams& params = {},
                                                   MeshSdfErrorField* out_error = nullptr,
                                                   MeshSdfStatus* status = nullptr);
[[nodiscard]] MeshSdfVolume build_mesh_sdf_checked(std::span<const Vec3> positions,
                                                   std::span<const u32> indices,
                                                   const MeshSdfParams& params = {},
                                                   MeshSdfErrorField* out_error = nullptr,
                                                   MeshSdfStatus* status = nullptr);

// Conservative sample in local space. The true surface is guaranteed inside
// [distance_minus_error, distance_plus_error]. An out-of-band voxel, an
// invalid volume/field, or a non-finite point returns the documented
// max-distance sentinel in both fields (no collision reported).
[[nodiscard]] MeshSdfConservativeSample sample_conservative(const MeshSdfVolume& volume,
                                                            const MeshSdfErrorField& errors,
                                                            const Vec3& local_pos) noexcept;
// Single conservative distance (d - err); the sentinel for out-of-band voxels.
// This is the value push-out must use to avoid thin-wall tunneling.
[[nodiscard]] f32 conservative_distance(const MeshSdfVolume& volume,
                                        const MeshSdfErrorField& errors,
                                        const Vec3& local_pos) noexcept;

[[nodiscard]] const char* mesh_sdf_status_name(MeshSdfStatus status) noexcept;

// Derives the dense volume grid every producer uses: the mesh-space AABB over the
// non-degenerate triangles, the cube around the largest extent padded by
// `params.padding`, the per-axis dimensions, the voxel size and the out-of-band
// sentinel. Pure: `out.grid.data` is left empty and no input is mutated. The CPU
// builder and a device-side producer both call this, so the two cannot disagree
// about the grid the voxel payload lives on. A degenerate or out-of-range
// triangle is reported through `status` exactly as the builder reports it.
[[nodiscard]] bool derive_mesh_sdf_volume_grid(std::span<const Vec3> positions,
                                              std::span<const u32> indices,
                                              const MeshSdfParams& params,
                                              MeshSdfVolume& out,
                                              MeshSdfStatus* status = nullptr) noexcept;

// Recomputes `content_hash` from the volume's own grid fields and its data, using
// the same rule every producer uses. A volume produced by anything other than
// `build_mesh_sdf` (a GPU build, a deserializer, a test fixture) must call this
// before the hash is compared or uploaded, so the value stays a function of the
// data rather than of who produced it.
void refresh_mesh_sdf_volume_content_hash(MeshSdfVolume& volume) noexcept;

struct MeshSdfPush {
    bool hit = false;
    Vec3 position{};
    Vec3 velocity{};
    Vec3 normal{};
};

// Mirrors whale_mesh_sdf_push() in shaders/glsl/include/mesh_sdf.glsl. The
// volume is local to `local_to_world`; the particle position and velocity are
// world-space. A penetrating particle is moved to the sampled surface along
// the local gradient, the inward normal velocity is reflected with
// `restitution`, and the tangent is damped by `1 - friction`.
[[nodiscard]] MeshSdfPush mesh_sdf_push_out(const MeshSdfVolume& volume,
                                            const Mat4& local_to_world,
                                            const Vec3& world_position,
                                            const Vec3& world_velocity,
                                            f32 restitution, f32 friction) noexcept;

// Opt-in conservative overload. Identical collision response to the dense
// overload, but the penetration depth comes from `conservative_distance`
// (d - err) instead of the raw sampled distance. Calling this at each substep
// clamps a high-speed particle against a wall thinner than one voxel. The
// gradient/sign convention is unchanged; out-of-band voxels report no hit.
[[nodiscard]] MeshSdfPush mesh_sdf_push_out(const MeshSdfVolume& volume,
                                             const MeshSdfErrorField& errors,
                                             const Mat4& local_to_world,
                                             const Vec3& world_position,
                                             const Vec3& world_velocity,
                                             f32 restitution, f32 friction) noexcept;

// --- Opt-in flat sparse narrow-band field -----------------------------------
//

// reference and the idea. Honest note: this is a FLAT
// SPARSE NARROW BAND -- a sorted sparse array of voxel records -- NOT an octree
// and NOT a copy of the the reference implementation. No sparse page table, mesh-tile
// build or octree hierarchy participates here.
//
// Only voxels whose exact surface distance is within `band_width` of the mesh
// are stored, so allocation scales with surface area x band, not grid volume.
// A broad phase walks only triangle AABBs expanded by the band (never the whole
// 64^3 grid). Each stored voxel carries its OWN conservative error bound: the
// true surface is guaranteed within [distance - error, distance + error] of the
// voxel centre. The base bound is half the cell diagonal (the exact SDF is
// 1-Lipschitz, so this alone is safe); a per-voxel triangle-density term is
// added as deliberate conservative slack so dense regions carry wider bounds.
//
// This is additive and opt-in: every existing dense / checked API and its
// default bytes are unchanged.

enum class MeshSdfBandUnit : u32 {
    Metres = 0, // band_width is in local-space metres
    Voxels = 1, // band_width is multiplied by the voxel size at build time
};

struct MeshSdfNarrowBandParams {
    u32 resolution = 32u;
    u64 max_voxels = 1u << 20u; // hard cap on STORED voxels (memory safety)
    f32 band_width = 2.0f;
    f32 padding = 0.05f;
    MeshSdfBandUnit band_unit = MeshSdfBandUnit::Metres;

 // cube-around-the-largest-extent box and its explicit `resolution`). With it
 // on, MeshSdfGridParams resolves the per-axis dimensions, bounds, voxel size
 // and local->volume scale from the mesh bounds, and `resolution` is ignored.

 // (BuildSignedDistanceField + MemoryForGenerateSignedDistanceFieldVolumeData),

    bool use_derived_grid = false;
};

// Per-axis extent floor. Every axis of the mesh bounds is raised to at least this
// so a flat plane (a zero-extent sheet) still yields positive voxel sizes instead
// of a degenerate grid. This mirrors
// `FVector3f::Max(GetExtent(), FVector3f::OneVector)`.
inline constexpr f32 kMeshSdfMinGridExtent = 1.0f;
// Pullback room, in voxels, for central-difference gradient reconstruction on a
// mostly two-sided mesh. uses.25f and only applies it to two-sided meshes,
// because the extra expansion adds real tracing cost.
inline constexpr f32 kMeshSdfTwoSidedExpandVoxels = 0.25f;

// Inputs to the derived-grid resolution. Whale has no cvars, so the values that

struct MeshSdfGridParams {
    f32 voxel_density = 8.0f; // voxels per local-space unit at scale 1
    f32 resolution_scale = 1.0f; // artist override of the per-mesh resolution
    u32 max_resolution = kMeshSdfMaxResolution; // per-axis clamp
    u32 border_voxels = 1u;   // one-voxel border for gradient reconstruction
    bool mostly_two_sided = false;
};

// The derived volume. Every field is finite and positive when `ok` is true.
struct MeshSdfGrid {
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 voxel_size{};
    u32 dims[3]{};
    f32 local_to_volume_scale = 0.0f;
    f32 max_distance = 0.0f; // local-space trace distance for the band
    bool two_sided_expanded = false;
    bool bounds_clamped = false; // a degenerate axis was raised to the floor
};

// Derives the volume box, per-axis dimensions, voxel size and local-to-volume
// scale for a mesh bounds. Pure: no input is mutated and no allocation happens.
//
// Coupled rules (all four, in this order):
// 1. Per-axis extent is raised to kMeshSdfMinGridExtent.
// 2. Dimensions come from voxel density: desired = extent * density * scale,
// rounded and clamped to [1, max_blocks] per axis, where max_blocks is
// max_resolution/2 when scale <= 1 and max_resolution above it.
// 3. A mostly-two-sided mesh first expands the bounds by one central-difference
// texel computed from THOSE dimensions (rule 2 output), so the pullback has
// room; the expansion is computed from the unexpanded box.
// 4. The final box is expanded by one border texel computed from the FINAL
// dimensions, so bilinear gradient reconstruction has a full voxel border.
// The local-to-volume scale normalizes the volume space to [-1, 1] on its largest
// axis, matching encoding contract.
[[nodiscard]] bool derive_mesh_sdf_grid(const Vec3& mesh_bounds_min, const Vec3& mesh_bounds_max,
                                        const MeshSdfGridParams& params, MeshSdfGrid& out) noexcept;

struct MeshSdfNarrowVoxel {
    u32 x = 0u;
    u32 y = 0u;
    u32 z = 0u;
    f32 distance = 0.0f;  // exact signed distance at the voxel centre
    f32 error = 0.0f;     // per-voxel conservative bound (>= half cell diagonal)
    Vec3 normal{};        // outward surface normal at the centre (unit length)
};

// The volume every narrow-band producer derives from the mesh bounds and the
// build params: per-axis dimensions, bounds, voxel size, the base error (half
// cell diagonal), the band width resolved to metres and the out-of-band sentinel.
struct MeshSdfNarrowGrid {
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 voxel_size{};
    u32 dims[3]{};
    f32 base_error = 0.0f;   // half cell diagonal (minimum bound)
    f32 band_width = 0.0f;  // metres, after the band-unit conversion
    f32 max_distance = 0.0f; // finite, positive out-of-band sentinel
    bool use_derived_grid = false;
};

// Pure: no input is mutated and no allocation happens. Degenerate
// (zero-area) triangles are skipped exactly as every producer skips them, so an
// out-of-range index is reported as InvalidIndex rather than clamped. The CPU
// builder and the GPU build in the renderer both call this, so dims, bounds,
// voxel size, band width, base error and the sentinel cannot drift between them.
[[nodiscard]] bool derive_mesh_sdf_narrow_grid(std::span<const Vec3> positions,
                                              std::span<const u32> indices,
                                              const MeshSdfNarrowBandParams& params,
                                              MeshSdfNarrowGrid& out,
                                              MeshSdfStatus* status = nullptr) noexcept;

struct MeshSdfNarrowBandStats {
    u64 allocated_voxels = 0u; // number of stored voxels
    u64 memory_bytes = 0u;     // payload bytes of the sparse voxel array
    f32 max_error = 0.0f;      // largest per-voxel bound actually stored
    f32 base_error = 0.0f;     // half cell diagonal (minimum bound)
    f32 band_width = 0.0f;     // configured band in metres
};

struct MeshSdfNarrowBand {
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    Vec3 voxel_size{};
    u32 dims[3]{};
    f32 max_distance = 0.0f; // finite, positive out-of-band sentinel
    f32 band_width = 0.0f;   // metres
    f32 base_error = 0.0f;   // half cell diagonal
    u64 content_hash = 0u;   // deterministic FNV over dims/bounds/stored voxels
 // True when the volume was built with the opt-in derived grid.
    bool use_derived_grid = false;
 // Sorted ascending by mesh_sdf_narrow_voxel_key(x, y, z) for O(log N) lookup.
    std::vector<MeshSdfNarrowVoxel> voxels;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] usize allocated_voxel_count() const noexcept;
    [[nodiscard]] u64 memory_bytes() const noexcept;
    [[nodiscard]] f32 max_error() const noexcept;
    [[nodiscard]] MeshSdfNarrowBandStats stats() const noexcept;
 // Bound for the stored voxel at grid coords; the sentinel when unstored.
    [[nodiscard]] f32 voxel_error(u32 x, u32 y, u32 z) const noexcept;
    [[nodiscard]] f32 voxel_error_at(const Vec3& local_pos) const noexcept;
};

// Deterministic packed key: 21 bits per axis (resolution is capped at 64).
[[nodiscard]] u64 mesh_sdf_narrow_voxel_key(u32 x, u32 y, u32 z) noexcept;

// Recomputes `content_hash` from the band's own grid fields and stored voxels,
// using the same rule every producer uses. A band assembled by anything other
// than `build_mesh_sdf_narrow_band` (a GPU build, a deserializer, a test
// fixture) must call this before the hash is compared or uploaded, so the
// value stays a function of the data rather than of who produced it.
void refresh_mesh_sdf_narrow_content_hash(MeshSdfNarrowBand& band) noexcept;

// Opt-in builders. Non-finite/degenerate inputs are rejected through `status`
// and leave the output empty. A caller may set a hard cap on stored voxels via
// params.max_voxels; exceeding it reports TooManyVoxels.
[[nodiscard]] MeshSdfNarrowBand build_mesh_sdf_narrow_band(
    std::span<const Vec3> positions, std::span<const u32> indices,
    const MeshSdfNarrowBandParams& params = {}, MeshSdfStatus* status = nullptr);
[[nodiscard]] MeshSdfNarrowBand build_mesh_sdf_narrow_band(
    const asset::CookedMesh& mesh, const MeshSdfNarrowBandParams& params = {},
    MeshSdfStatus* status = nullptr);

// Conservative sample on the sparse field. The cell containing `local_pos` is
// looked up; a stored voxel returns [distance - error, distance + error], while
// an unstored cell, a point outside the bounds, an invalid field or a non-finite
// point returns the documented max-distance sentinel in BOTH fields.
[[nodiscard]] MeshSdfConservativeSample sample_conservative(
    const MeshSdfNarrowBand& field, const Vec3& local_pos) noexcept;
[[nodiscard]] f32 conservative_distance(const MeshSdfNarrowBand& field,
                                        const Vec3& local_pos) noexcept;

// Narrow-band push-out. Identical collision response to the dense overload,
// but penetration uses the stored per-voxel conservative distance (d - err) so
// a fast particle cannot tunnel through a wall thinner than one voxel. The
// surface normal comes from the sparse distance gradient (falling back to the
// stored per-voxel normal at band edges). Unstored cells report no hit.
[[nodiscard]] MeshSdfPush mesh_sdf_push_out(const MeshSdfNarrowBand& field,
                                            const Mat4& local_to_world,
                                            const Vec3& world_position,
                                            const Vec3& world_velocity,
                                            f32 restitution, f32 friction) noexcept;

} // namespace whale::ember
