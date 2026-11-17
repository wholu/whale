#pragma once

#include "whale/scene/Hlod.h"
#include "whale/mosaic/Mosaic.h"

#include <cstddef>
#include <vector>

namespace whale {

// Per-cell HLOD bridge between world streaming and G3 (HlodHandoff). G3 owns
// the distance switch, 0.1 s cross-fade, hysteresis, and collision stub; this
// class only describes one coarse proxy per streamed cell plus one far proxy
// per 4 x 4 cell group.
//
// Distance model (defaults, 256 m cells):
//   full cell detail      0 .. 640 m from the cell centre
//   cell proxy (near)     640 m .. 1.28 km
//   far group proxy       1.28 km .. 1.792 km (Mosaic HLOD ring)
//   released              beyond the streaming HLOD ring
// The near switch (2.5 cells) is larger than the load radius (2 cells, 512 m)
// so a cell is already represented by its proxy when streaming unloads it at
// 768 m; that ordering is what makes the handoff pop-free.
struct MosaicHlodConfig {
    bool enabled = true;
    f32 near_transition_m = 640.0f;
    f32 far_transition_m = 1280.0f;
    f32 fade_seconds = 0.1f;
    // Far groups span this many cells on each axis. 4 x 4 x 256 m = 1 km.
    u32 far_group_cells = 4;
    // A cell whose fine data is missing or budget-deferred still draws its
    // coarse proxy immediately instead of leaving a hole. The proxy keeps the
    // parent group link so the far tier can take over beyond the coarse ring.
    bool fallback_missing_fine = true;
    // Distance measurement for `near_transition_m` / `far_transition_m`. When
    // false (default) the camera is compared against a proxy's bounds centre,
    // which keeps the detail inside a cell the camera is standing in. When true
    // the comparison reaches the nearest point of those bounds, so a wide cell
    // and a narrow one switch at the same distance from their geometry.
    //


    bool nearest_point_transition = false;
};

struct MosaicHlodStats {
    std::size_t cell_proxies = 0;
    std::size_t far_proxies = 0;
    std::size_t source_items = 0;
    std::size_t draws = 0;
    std::size_t source_draws = 0;
    std::size_t proxy_draws = 0;
    // Proxies engaged immediately because their fine cell was not resident.
    std::size_t fallback_proxies = 0;
};

class MosaicHlod {
public:
    explicit MosaicHlod(MosaicHlodConfig config = {});

    [[nodiscard]] const MosaicHlodConfig& config() const noexcept { return config_; }
    void set_config(const MosaicHlodConfig& config);

    void reset();

    // Rebuilds the proxy table from the partition's current resident cells and
    // advances the G3 fade. `cell_radius` is normally
    // Mosaic::config().hlod_radius.
    void update(Scene& scene, const Mosaic& partition, const Vec3& camera, i32 cell_radius,
                f32 dt);

    [[nodiscard]] const scene::HlodFrame& frame() const noexcept { return handoff_.frame(); }
    [[nodiscard]] f32 proxy_weight(u32 proxy_id) const { return handoff_.proxy_weight(proxy_id); }
    [[nodiscard]] const MosaicHlodStats& stats() const noexcept { return stats_; }
    [[nodiscard]] bool valid() const noexcept { return handoff_.valid(); }

    // Test/debug access: the proxy id representing a cell, or kInvalidHlodId.
    [[nodiscard]] u32 proxy_for_cell(const CellCoord& cell) const;

private:
    MosaicHlodConfig config_{};
    scene::HlodHandoff handoff_;
    MosaicHlodStats stats_{};
    std::map<CellCoord, u32> proxy_by_cell_;
};

} // namespace whale
