#pragma once

// E6 landscape and foliage authoring. This module is graphics-independent: the terrain
// heightfield, splat weights, brush evaluation, foliage scatter and stroke undo all run
// headless so unit tests do not need a Vulkan device. The renderer-side terrain mesh and
// foliage instancing land separately (R7); the editor viewport only draws the brush
// preview overlay.
//
// Height data is stored normalized [0, 1] and converted to meters through height_scale.
// Splat weights are four normalized layers whose sum is 1 at every vertex. Foliage is a
// list of instances per type, with density expressed per 1000 m^2 to match the reference's foliage
// density convention.

#include "whale/core/Config.h"
#include "whale/editor/Gizmo.h"
#include "whale/math/Vec.h"
#include "whale/scene/Entity.h"
#include "whale/scene/SceneSerialization.h"
#include "whale/terrain/PagedHeightfield.h"

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {
class SceneDocument;
class UndoStack;
} // namespace whale::editor

namespace whale {

inline constexpr u32 kLandscapeLayerCount = 4;
inline constexpr u32 kLandscapeDefaultResolution = 512;
inline constexpr f32 kLandscapeDefaultSizeMeters = 1000.0f;
inline constexpr f32 kLandscapeDefaultHeightScale = 250.0f;
// Version 2 stores heights as deterministic paged-heightfield pages. Version 1 dense-u16
// payloads are still accepted on load for existing scenes.
inline constexpr u32 kLandscapeFormatVersion = 2;

// Layer names are purely presentational; the renderer receives the four weights.
[[nodiscard]] const char* landscape_layer_name(u32 layer);

struct FoliageType {
 // Cooked mesh reference. The renderer resolves it when R7 foliage instancing lands.
    std::string mesh = "assets/foliage/grass.kmesh";
 // Instances per 1000 m^2, matching the reference's UFoliageType::Density unit.
    f32 density = 100.0f;
 // Reject a new instance within this distance of an existing one.
    f32 min_radius = 0.4f;
    f32 min_scale = 0.75f;
    f32 max_scale = 1.25f;
};

struct FoliageInstance {
    Vec3 position{};
    f32 yaw = 0.0f;
    f32 scale = 1.0f;
};

// Authoring payload for one terrain. Deliberately a plain struct: the scene registry
// stores it directly and the editor serializes it through SceneComponentCodec.
struct LandscapeComponent {
    u32 resolution = 0;
    f32 size_meters = kLandscapeDefaultSizeMeters;
    f32 height_scale = kLandscapeDefaultHeightScale;

 // Normalized heights, row-major: index = z * resolution + x.
    std::vector<f32> heights;
 // Per-layer splat weights, same indexing, each texel sums to 1.
    std::array<std::vector<f32>, kLandscapeLayerCount> splat;

    std::vector<FoliageType> foliage_types;
 // foliage_instances[i] belongs to foliage_types[i].
    std::vector<std::vector<FoliageInstance>> foliage_instances;

    [[nodiscard]] bool valid() const noexcept {
        if (resolution < 2 || size_meters <= 0.0f || height_scale <= 0.0f ||
            heights.size() != static_cast<usize>(resolution) * resolution) {
            return false;
        }
        for (const auto& layer : splat) {
            if (layer.size() != heights.size()) {
                return false;
            }
        }
        return foliage_instances.size() == foliage_types.size();
    }

 // (Re)allocates an empty terrain: heights at zero, layer 0 fully weighted.
    void reset(u32 res, f32 size, f32 height_scale_meters);

    [[nodiscard]] usize texel_count() const noexcept {
        return static_cast<usize>(resolution) * resolution;
    }
    [[nodiscard]] usize index(u32 x, u32 y) const noexcept {
        return static_cast<usize>(y) * resolution + x;
    }
    [[nodiscard]] f32 grid_step_meters() const noexcept {
        return resolution < 2 ? size_meters : size_meters / static_cast<f32>(resolution - 1);
    }
    [[nodiscard]] f32 half_size_meters() const noexcept { return size_meters * 0.5f; }

 // Grid -> world. x/z are centered on the origin, y is meters.
    [[nodiscard]] Vec3 world_position(u32 x, u32 y) const noexcept;
 // World x/z -> fractional grid coordinates. Returns false outside the terrain.
    [[nodiscard]] bool world_to_grid(f32 world_x, f32 world_z, f32& grid_x,
                                     f32& grid_z) const noexcept;
 // Bilinear height in meters. Clamps at the terrain border.
    [[nodiscard]] f32 sample_height(f32 world_x, f32 world_z) const noexcept;
    [[nodiscard]] Vec3 sample_normal(f32 world_x, f32 world_z) const noexcept;
 // Bilinear grouped layer weight; renormalized so the four layers sum to 1.
    [[nodiscard]] std::array<f32, kLandscapeLayerCount> sample_splat(f32 world_x, f32 world_z) const;

 // Authoring bridge to the runtime terrain type. The renderer, collision query and
 // navigation read the returned paged field, so there is one interpolation/sampling path
 // after authoring.
    [[nodiscard]] terrain::PagedHeightfield to_paged_heightfield() const;
    [[nodiscard]] bool from_paged_heightfield(const terrain::PagedHeightfield& field);

    [[nodiscard]] f32 height_normalized(u32 x, u32 y) const noexcept {
        if (resolution == 0u || heights.size() < index(resolution - 1u, resolution - 1u) + 1u ||
            x >= resolution || y >= resolution) {
            return 0.0f;
        }
        return heights[index(x, y)];
    }
    [[nodiscard]] f32 layer_weight(u32 layer, u32 x, u32 y) const noexcept {
        if (layer >= kLandscapeLayerCount || resolution == 0u || x >= resolution ||
            y >= resolution || splat[layer].size() < index(resolution - 1u, resolution - 1u) + 1u) {
            return 0.0f;
        }
        return splat[layer][index(x, y)];
    }
    void normalize_texel(u32 x, u32 y) noexcept;
};

struct LandscapeRayHit {
    Vec3 position{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 u = 0.0f;
    f32 v = 0.0f;
};

// Ray-marches the heightfield, then bisects for sub-texel precision. Returns nullopt
// when the ray misses the terrain bounds or never descends below the surface.
[[nodiscard]] std::optional<LandscapeRayHit> raycast_landscape(const LandscapeComponent& landscape,
                                                              const editor::Ray& ray,
                                                              f32 max_distance = 100000.0f);

enum class LandscapeTool : u8 {
    SculptRaise,
    SculptLower,
    SculptSmooth,
    SculptFlatten,
    PaintLayer,
    FoliagePaint,
    FoliageErase,
};

[[nodiscard]] const char* landscape_tool_name(LandscapeTool tool);
[[nodiscard]] bool landscape_tool_paints_foliage(LandscapeTool tool);

struct LandscapeBrushSettings {
    LandscapeTool tool = LandscapeTool::SculptRaise;
 // World-space radius in meters.
    f32 radius = 25.0f;
 // Fraction of the radius used for the feather band: 0 = hard edge, 1 = linear
 // from the center, matching the reference's brush falloff slider.
    f32 falloff = 0.5f;
    f32 strength = 0.5f;
    u32 layer = 0;
 // PaintLayer: erase the layer instead of adding it.
    bool invert = false;
    u32 foliage_type = 0;
 // Scatter pressure (the reference's PaintDensity) in [0, 1].
    f32 foliage_pressure = 1.0f;
    u32 seed = 0x9E3779B9u;

 // Filled by LandscapeEditor::begin_stroke for SculptFlatten; normalized height.
    f32 flatten_height = 0.0f;
};

// Brush falloff weight for a world-space distance from the brush center. Inside the hard
// core the weight is 1; across the falloff band it follows smoothstep to 0 at the radius.
[[nodiscard]] f32 landscape_brush_weight(f32 distance_meters, f32 radius, f32 falloff);

struct LandscapeBrushPreview {
    bool valid = false;
    Vec3 center{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 radius = 0.0f;
    f32 inner_radius = 0.0f;
 // Inclusive texel bounds covered by the brush. max < min means empty.
    u32 min_x = 0;
    u32 min_y = 0;
    u32 max_x = 0;
    u32 max_y = 0;

 // World-space rings used by the viewport overlay (outer radius, falloff core).
    std::vector<Vec3> outer_ring;
    std::vector<Vec3> inner_ring;

    [[nodiscard]] bool empty() const noexcept { return max_x < min_x || max_y < min_y; }
    [[nodiscard]] f32 weight_at(f32 world_x, f32 world_z) const noexcept;
};

// Raycasts the terrain and evaluates the brush footprint. `segments` controls the
// preview ring resolution (clamped to at least 8).
[[nodiscard]] LandscapeBrushPreview build_brush_preview(const LandscapeComponent& landscape,
                                                        const editor::Ray& ray,
                                                        const LandscapeBrushSettings& settings,
                                                        u32 segments = 48);

struct LandscapeDabResult {
    u32 texels = 0;
    u32 foliage_added = 0;
    u32 foliage_removed = 0;
    bool changed = false;
};

// Applies one brush dab at the preview center. The preview must come from the same
// landscape and settings.
LandscapeDabResult apply_brush_dab(LandscapeComponent& landscape,
                                   const LandscapeBrushSettings& settings,
                                   const LandscapeBrushPreview& preview);

// Scatters foliage inside the brush footprint. `rng_state` is advanced so consecutive
// dabs in a stroke are deterministic. Returns the number of instances added.
u32 scatter_foliage_dab(LandscapeComponent& landscape, u32 type_index, const Vec3& center,
                        f32 radius, f32 pressure, u64& rng_state);
// Removes instances inside the footprint with probability weight * strength.
u32 erase_foliage_dab(LandscapeComponent& landscape, u32 type_index, const Vec3& center,
                      f32 radius, f32 falloff, f32 strength, u64& rng_state);

// Fills the whole terrain for a type, rejecting instances closer than min_radius.
// Test/demo helper for the 10k foliage gate and the editor's Fill button.
u32 fill_foliage(LandscapeComponent& landscape, u32 type_index, u32 count, u64 seed);

// Binary payload (little-endian) used by the SceneComponentCodec and by tests.
[[nodiscard]] std::vector<u8> encode_landscape(const LandscapeComponent& landscape);
[[nodiscard]] bool decode_landscape(LandscapeComponent& landscape, std::span<const u8> payload);

// Codec registered with SceneDocument so terrain rides inside .whalescene and scene
// snapshots (structural undo, PIE autosave) restore it verbatim.
[[nodiscard]] SceneComponentCodec make_landscape_codec(Scene& scene);

// Opt-in guard for the landscape stroke state machine.
//
// (protect landscape spline tools


// delegate or spline tool handle, so the owning target's validity is re-checked at
// the existing state-machine entry points instead of from a listener; there is no
// listener handle to unregister. The gate is per-editor and defaults OFF, so every
// legacy call path stays byte-identical until a host opts in.
enum class LandscapeCleanupEvent : u8 {
    GuardedRetarget,
    TargetCleanup,
    IgnoredForeignCleanup,
};

using LandscapeCleanupObserver = void (*)(LandscapeCleanupEvent event, Entity entity);

struct LandscapeCleanupGuard {
    bool enabled = false;
 // One per guarded retarget that abandons an active stroke.
    usize guarded_retargets = 0;
 // One per dead *owning* target whose stale tool was deactivated.
    usize target_cleanups = 0;
 // One per remembered landscape that was invalidated while a different target
 // was active; the active stroke is deliberately left alone.
    usize ignored_foreign_cleanups = 0;
 // Dirty publications made by this editor while the gate is enabled. Lets tests
 // assert that a dead target publishes no dirty change and a fresh stroke publishes
 // exactly one.
    usize dirty_updates = 0;
    LandscapeCleanupObserver observer = nullptr;

 // Counters only: the gate and observer survive a reset.
    void reset() noexcept {
        guarded_retargets = 0;
        target_cleanups = 0;
        ignored_foreign_cleanups = 0;
        dirty_updates = 0;
    }
};

// Editor-facing session state: owns the target entity, brush settings, brush preview,
// stroke transaction and undo recording. UI-free so tests drive it directly.
class LandscapeEditor {
public:
    LandscapeEditor(Scene& scene, editor::UndoStack& undo, editor::SceneDocument& document);

    [[nodiscard]] Entity target() const noexcept { return target_; }
    void set_target(Entity entity) noexcept;

 // Opt-in world-cleanup guard (default OFF). The whole guard state is copyable so a
 // test/guard can save and restore enabled + counters as one value.
    [[nodiscard]] LandscapeCleanupGuard& cleanup_guard() noexcept { return guard_; }
    [[nodiscard]] const LandscapeCleanupGuard& cleanup_guard() const noexcept { return guard_; }
    void set_cleanup_guard_enabled(bool enabled) noexcept { guard_.enabled = enabled; }
    [[nodiscard]] bool cleanup_guard_enabled() const noexcept { return guard_.enabled; }
    void set_cleanup_guard_observer(LandscapeCleanupObserver observer) noexcept {
        guard_.observer = observer;
    }
    void reset_cleanup_guard_counters() noexcept { guard_.reset(); }
    [[nodiscard]] usize guarded_retargets() const noexcept { return guard_.guarded_retargets; }
    [[nodiscard]] usize target_cleanups() const noexcept { return guard_.target_cleanups; }
    [[nodiscard]] usize ignored_foreign_cleanups() const noexcept {
        return guard_.ignored_foreign_cleanups;
    }
    [[nodiscard]] usize dirty_updates() const noexcept { return guard_.dirty_updates; }

 // Creates (or resets) the landscape entity and selects it as the brush target.
    Entity create_landscape(u32 resolution = kLandscapeDefaultResolution,
                            f32 size_meters = kLandscapeDefaultSizeMeters,
                            f32 height_scale = kLandscapeDefaultHeightScale,
                            std::string name = "Landscape");

    [[nodiscard]] bool has_landscape() const noexcept;
    [[nodiscard]] LandscapeComponent* component() noexcept;
    [[nodiscard]] const LandscapeComponent* component() const noexcept;

 // "Landscape mode" is the viewport editing toggle; the panel and viewport share it.
    [[nodiscard]] bool editing() const noexcept { return editing_; }
    void set_editing(bool editing) noexcept { editing_ = editing; }

    [[nodiscard]] LandscapeBrushSettings& brush() noexcept { return brush_; }
    [[nodiscard]] const LandscapeBrushSettings& brush() const noexcept { return brush_; }

 // Updates the hover preview from a viewport ray. Returns preview.valid.
    bool update_preview(const editor::Ray& ray, u32 segments = 48);
    [[nodiscard]] const LandscapeBrushPreview& preview() const noexcept { return preview_; }

 // Stroke lifetime: begin -> N x apply_stroke -> end (records undo) or cancel.
    bool begin_stroke();
    bool apply_stroke(const editor::Ray& ray);
 // Variant that reuses an already computed preview (tests, demo strokes).
    bool apply_dab_at(const Vec3& world_center);
    bool end_stroke();
 // Returns true only when an active stroke was actually cancelled and its snapshot
 // restored. After a guarded retarget/dead-target cleanup there is nothing stale to
 // restore, so this returns false (gate OFF callers that ignore the result are unchanged).
    bool cancel_stroke();
    [[nodiscard]] bool stroke_active() const noexcept { return stroke_active_; }
 // Read-only diagnostic: whether a stroke snapshot still backs stroke_active_.
    [[nodiscard]] bool stroke_snapshot_valid() const noexcept { return before_.valid(); }

 // Convenience for the panel: add a type and fill a count of instances.
    u32 add_foliage_type(FoliageType type);
    u32 fill_foliage_type(u32 type_index, u32 count);
    [[nodiscard]] usize foliage_count() const;
    [[nodiscard]] usize foliage_count(u32 type_index) const;

 // Brush preview ring helper shared with the viewport overlay: builds a world ring
 // for an arbitrary radius around `hit` (used for the cursor disc when hovering).
    [[nodiscard]] static std::vector<Vec3> preview_ring(const LandscapeComponent& landscape,
                                                        const Vec3& center, f32 radius,
                                                        u32 segments);

private:
    [[nodiscard]] LandscapeComponent* target_component() noexcept;
    void record_undo(Entity entity, const LandscapeComponent& before);
    void mark_dirty();

 // Guarded state-machine helpers. All are no-ops with the gate OFF.
    void remember_target(Entity entity) noexcept;
    void forget_target(Entity entity) noexcept;
    void notify_cleanup(LandscapeCleanupEvent event, Entity entity) noexcept;
    void abandon_stale_stroke(Entity stale_target) noexcept;
    void deactivate_dead_target() noexcept;
 // Scans remembered targets for invalidation. A dead owning target deactivates the
 // tool; a dead foreign target only counts as ignored. Returns false when the owning
 // target was just cleaned up.
    [[nodiscard]] bool check_target_cleanup() noexcept;

    Scene& scene_;
    editor::UndoStack& undo_;
    editor::SceneDocument& document_;
    Entity target_ = kInvalidEntity;

    bool editing_ = false;
    LandscapeBrushSettings brush_{};
    LandscapeBrushPreview preview_{};

    bool stroke_active_ = false;
    bool touched_ = false;
    u64 dab_index_ = 0;
    u32 dirty_min_x_ = 0;
    u32 dirty_min_y_ = 0;
    u32 dirty_max_x_ = 0;
    u32 dirty_max_y_ = 0;
    bool dirty_empty_ = true;
    bool foliage_changed_ = false;
    LandscapeComponent before_{};

 // Under the gate, the entity a real stroke belongs to. A stale latch left by a
 // legacy (gate-off) retarget never matches the current target and so cannot block
 // Fill. Default state is invalid; it is only read while the gate is enabled.
    Entity stroke_owner_ = kInvalidEntity;

 // Every target this editor has ever selected is remembered while the guard runs so
 // an invalidation can be classified as owning vs foreign at the entry points (Whale
 // has no world-cleanup delegate to tell us directly).
    std::vector<Entity> tracked_targets_;
    LandscapeCleanupGuard guard_{};
};

} // namespace whale
