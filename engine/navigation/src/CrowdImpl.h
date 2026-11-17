// Internal state shared by Crowd.cpp (lifecycle) and CrowdSteering.cpp
// (stepping, targets, views). Detour headers stay inside engine/navigation.
#pragma once

#include "whale/navigation/Crowd.h"
#include "whale/navigation/NavMesh.h"

#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <vector>

namespace whale::navigation {

// Slot i of the crowd pool. Detour recycles its own agent slots, so a Whale slot
// carries the generation that makes an id unique across reuse, plus the params
// and target needed to answer queries without walking the Detour agent again.
struct CrowdSlot {
    u32 detour_index = 0;
    u16 generation = 0;
    bool alive = false;
    bool obstacle = false;
    CrowdAgentParams params{};
    Vec3 target{};
    bool has_target = false;
};

struct Crowd::Impl {
    dtCrowd* crowd = nullptr;
    dtNavMesh* detour_mesh = nullptr;
    const NavMesh* mesh = nullptr;
    CrowdSettings settings{};

    std::vector<CrowdSlot> slots;

    [[nodiscard]] u32 live_agents() const noexcept;
    [[nodiscard]] u32 live_obstacles() const noexcept;

    // Packs (generation, slot). Any id whose generation no longer matches the
    // slot's is stale and resolves to nullptr.
    [[nodiscard]] CrowdSlot* resolve(u32 id) noexcept;

    // Finds a free slot, or returns kInvalidAgent when the pool is exhausted.
    [[nodiscard]] u32 take_slot(bool obstacle);
    void release_slot(CrowdSlot& slot) noexcept;

    // Projects `position` onto the navmesh within `query_extent`. Returns false
    // when no walkable polygon is in range.
    [[nodiscard]] bool project(const Vec3& position, dtPolyRef& ref, Vec3& out) const;

    // Applies an id to an already-filled slot.
    [[nodiscard]] static u32 make_id(u32 slot, u16 generation) noexcept;
};

namespace crowd_detail {

// Clamps every parameter into the range Detour documents, mapping non-finite
// values to the documented default. Called on add and on parameter updates so a
// NaN from a data table cannot reach the solver.
[[nodiscard]] CrowdAgentParams sanitize(const CrowdAgentParams& params,
                                        const CrowdSettings& settings) noexcept;

// Maps the Whale parameter block onto Detour's, including the update flags.
[[nodiscard]] dtCrowdAgentParams to_detour(const CrowdAgentParams& params,
                                          const CrowdSettings& settings) noexcept;

[[nodiscard]] CrowdAgentState to_state(int detour_state) noexcept;
[[nodiscard]] CrowdTargetState to_target_state(int detour_target_state) noexcept;

// FNV-1a step used by the state fingerprint.
inline u64 fnv_step(u64 hash, u64 value) noexcept {
    for (int byte = 0; byte < 8; ++byte) {
        hash ^= (value >> (byte * 8)) & 0xFFu;
        hash *= 0x100000001B3ull;
    }
    return hash;
}

} // namespace crowd_detail
} // namespace whale::navigation
