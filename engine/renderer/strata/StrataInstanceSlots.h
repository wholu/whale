#pragma once

// Per-instance argument slots for the Strata cull (lane C.3).
//
// The sample used to build **one culler per draw item**. That is correct but it does not scale: the
// demo already creates 80+ cullers, and each one owns its own descriptor sets (main + repair per frame
// slot), indirect argument buffer, visible list and rejection list. Ten copies of one vase cost ten of
// everything even though all ten walk the same immutable cluster table (see docs/strata.md 8.1 for the
// table half of that fix).
//
// The fix is to let one culler cover every instance of a mesh. That needs three things, and this
// header is the device-free specification for the first two:
//
//   1. **Instance models.** A culler carries a per-frame list of local-to-world matrices instead of one
//      matrix in its uniform block. A cluster is visible if *any* instance sees it, and each visible
//      pair gets its own argument record.
//   2. **Slot table.** The draw argument's `firstInstance` is the only float-free channel that reaches
//      a vertex shader, and it currently carries the cluster index. It now carries a *slot*: an index
//      into a table of `(cluster, instance)` pairs. `visible[]` keeps the cluster index for the
//      existing readers and tests, so a culler without instances keeps writing exactly the bytes it
//      writes today.
//   3. **Draw path** (C.3b, not here): the vertex stage resolves `slot -> (cluster, instance)` and
//      reads the instance model from the same buffer.
//
// Everything below is arithmetic over plain data, so the GPU cut can be tested against it exactly:
// same clusters, same models, same planes, same pair list.
//
// Off state: `instance_count == 0` means "one instance, the uniform's model matrix", which is the
// pre-slot behaviour and the reason a static item's frame stays byte-identical.

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <cstdint>
#include <span>
#include <vector>

namespace whale::renderer::strata {

// Words per slot in the GPU table: cluster index, instance index.
inline constexpr u32 kStrataSlotWords = 2u;
// A culler that carries instances holds at most this many. The uniform block's capacity comes from
// the argument buffer, so this only bounds the *model* list, which the sample fills from the scene
// graph; 256 instances of one mesh covers every demo scene and keeps the matrix buffer at 16 KiB.
inline constexpr u32 kStrataMaxInstances = 256u;

// One (cluster, instance) pair the cut selected.
struct StrataVisiblePair {
    u32 cluster = 0;
    u32 instance = 0;
};

// Local-to-world matrix for one instance, plus the uniform scale its cluster sphere needs.
//
// The cull shader scales a cluster radius by the model matrix's largest axis length. With N instances
// that becomes one scale per instance, which the shader derives per matrix exactly as it does today
// for the single matrix - `strata_instance_scale()` is the CPU mirror so a test can pin it.
[[nodiscard]] f32 strata_instance_scale(const Mat4& model);

// Conservative sphere test mirroring the six-plane test in strata_cull.comp: a sphere is visible when
// every plane's signed distance is at least `-radius`. `planes` holds four floats per plane (xyz
// normal, w offset) and may be empty, which means "no frustum" and accepts everything.
[[nodiscard]] bool strata_sphere_visible(std::span<const f32> planes, const Vec3& center, f32 radius);

// Packs `models` into a flat float span, row-major, 16 floats per instance. Returns the number of
// instances written (0 when the source is empty or the destination is too small, so a caller cannot
// accidentally upload garbage). Non-finite matrices are replaced by the identity rather than skipped:
// skipping would silently renumber instances and mismatch the slot table.
[[nodiscard]] u32 strata_pack_instance_models(std::span<const Mat4> models, std::span<f32> out);

// CPU reference for the instanced cut. For every cluster and every instance whose model puts the
// cluster's sphere inside `planes`, appends a `StrataVisiblePair` in a deterministic order: cluster
// index ascending, then instance index ascending. `cluster` carries the mesh-space sphere; `radius` is
// already scaled by the instance. An empty `planes` span means "no frustum", as on the GPU.
[[nodiscard]] u32 strata_instanced_visible_pairs(
    std::span<const Vec3> cluster_centers, std::span<const f32> cluster_radii,
    std::span<const Mat4> models, std::span<const f32> planes,
    std::vector<StrataVisiblePair>& out);

// Slot table as the shader writes it: `kStrataSlotWords` u32 per slot. Used by the readback tests to
// check that the GPU table and the reference pair list agree.
void strata_write_slot_table(std::span<const StrataVisiblePair> pairs, std::span<u32> out);

// Inverse of `strata_write_slot_table()` for one entry. Returns false when the span is too small.
[[nodiscard]] bool strata_read_slot_table(std::span<const u32> table, u32 slot, StrataVisiblePair& out);

} // namespace whale::renderer::strata
