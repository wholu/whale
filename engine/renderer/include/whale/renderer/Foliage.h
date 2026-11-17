#pragma once

#include "whale/core/Config.h"
#include "whale/math/Frustum.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Landscape.h"

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace whale::renderer {

inline constexpr u32 kFoliageTypeCount = 4;

// Foliage scatter and culling data. Instances are grouped by (cell, type) so the renderer can
// upload one storage buffer once and issue one instanced draw per visible cell range. The CPU
// cull only has to reject whole cells, which is what makes 50k instances cheap on the UHD
// reference machine.
struct FoliageType {
    Vec4 tint{0.35f, 0.55f, 0.25f, 1.0f}; // rgb tint, a unused
    f32 density_per_100m2 = 3.0f;
    f32 min_scale = 0.75f;
    f32 max_scale = 1.35f;
    f32 max_distance = 220.0f; // metres; cells beyond this are culled
    f32 wind_strength = 0.18f;
    f32 max_slope_cos = 0.55f; // cos(angle) between the terrain normal and +Y
    f32 layer_threshold = 0.15f;
    f32 sink = 0.06f;        // metres below the terrain sample to hide the base
    u32 preferred_layer = 0; // splat channel that must carry layer_threshold
};

struct FoliageSettings {
    u32 seed = 1337;
    u32 cell_size = 64; // matches the landscape chunk size
    f32 density_scale = 1.0f;
    // Zero disables the target cap. The default gate sets 50,000.
    u32 target_instances = 50000;
    u32 max_instances = 50000;
    std::array<FoliageType, kFoliageTypeCount> types{};
};

// Returns grass/bush/tree/flower densities chosen so a 1 km terrain produces more than 50k
// candidates, letting the deterministic target trim reach the 50k gate after slope/layer
// rejection.
[[nodiscard]] FoliageSettings default_foliage_settings();

// 64-byte GPU instance record. Shader contract: shaders/glsl/foliage.vert.
struct FoliageInstance {
    Vec3 position;
    f32 scale = 1.0f;
    f32 yaw = 0.0f;
    f32 phase = 0.0f;
    u32 type = 0;
    u32 seed = 0;
    Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 params{0.0f, 220.0f, 0.18f, 0.0f}; // fade start, max distance, wind, flags
};

static_assert(sizeof(FoliageInstance) == 64, "FoliageInstance must stay 64 bytes");
static_assert(offsetof(FoliageInstance, position) == 0);
static_assert(offsetof(FoliageInstance, scale) == 12);
static_assert(offsetof(FoliageInstance, yaw) == 16);
static_assert(offsetof(FoliageInstance, phase) == 20);
static_assert(offsetof(FoliageInstance, type) == 24);
static_assert(offsetof(FoliageInstance, seed) == 28);
static_assert(offsetof(FoliageInstance, tint) == 32);
static_assert(offsetof(FoliageInstance, params) == 48);

struct FoliageCell {
    u32 x = 0;
    u32 z = 0;
    AABB bounds{};
};

// A contiguous run of instances that share a cell. `first_instance` is a direct index into
// FoliageField::instances() and becomes the instanced draw's firstInstance. Types are carried
// per instance (tint, scale, wind), so a mixed cell still renders in one draw.
struct FoliageRange {
    u32 cell = 0;
    u32 first_instance = 0;
    u32 instance_count = 0;
    f32 max_distance = 0.0f;
};

struct FoliageDraw {
    u32 cell_x = 0;
    u32 cell_z = 0;
    u32 first_instance = 0;
    u32 instance_count = 0;
    f32 distance = 0.0f;
};

struct FoliageCullResult {
    std::vector<FoliageDraw> draws;
    u32 visible_instances = 0;
    u32 culled_instances = 0;
    u32 total_instances = 0;
    f64 cull_ms = 0.0;
};

class FoliageField {
public:
    [[nodiscard]] bool create(const Landscape& landscape, const FoliageSettings& settings);

    [[nodiscard]] bool valid() const { return !instances_.empty(); }
    [[nodiscard]] const FoliageSettings& settings() const { return settings_; }
    [[nodiscard]] std::span<const FoliageInstance> instances() const { return instances_; }
    [[nodiscard]] std::span<const FoliageCell> cells() const { return cells_; }
    [[nodiscard]] std::span<const FoliageRange> ranges() const { return ranges_; }
    [[nodiscard]] u32 instance_count() const { return static_cast<u32>(instances_.size()); }
    [[nodiscard]] u32 cell_count() const { return static_cast<u32>(cells_.size()); }
    [[nodiscard]] u32 range_count() const { return static_cast<u32>(ranges_.size()); }
    [[nodiscard]] u32 cells_x() const { return cells_x_; }
    [[nodiscard]] u32 cells_z() const { return cells_z_; }

    [[nodiscard]] FoliageCullResult cull(const Frustum& frustum, const Vec3& camera_position,
                                         f32 density_scale = 1.0f) const;

private:
    FoliageSettings settings_{};
    u32 cells_x_ = 0;
    u32 cells_z_ = 0;
    std::vector<FoliageInstance> instances_;
    std::vector<FoliageCell> cells_;
    std::vector<FoliageRange> ranges_;
};

// Crossed-quad foliage primitive: two perpendicular 1 m x 1 m quads rooted at the origin.
// Eight vertices, four triangles. The instance transform supplies yaw, scale and tint.
struct FoliageVertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
};

static_assert(sizeof(FoliageVertex) == 32, "FoliageVertex must stay 32 bytes");
static_assert(offsetof(FoliageVertex, position) == 0);
static_assert(offsetof(FoliageVertex, normal) == 12);
static_assert(offsetof(FoliageVertex, uv) == 24);

struct FoliageMesh {
    std::vector<FoliageVertex> vertices;
    std::vector<u32> indices;
};

[[nodiscard]] FoliageMesh build_foliage_quad_mesh();

} // namespace whale::renderer
