#include "whale/editor/Landscape.h"

#include "whale/editor/SceneDocument.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>

namespace whale {
namespace {

// Normalized height added per dab at strength 1. At the default 250 m height scale this
// is 2.5 m per dab, so a short drag raises a visible ridge without exploding.
constexpr f32 kSculptStep = 0.01f;
constexpr usize kMaxSerializedInstances = 8u * 1024u * 1024u;
constexpr u32 kMaxSerializedResolution = 4096;
constexpr u32 kMaxSerializedTypes = 1024;

inline f32 clamp01(f32 value) { return clamp(value, 0.0f, 1.0f); }

// image sampling clamps pixel

// texel-space form of VtexResidency.cpp's vtex_uv_wrap / vtex_uv_clamp / vtex_uv_to_page guards.
// The landscape grid coordinate is already clamped to [0, last], so the same NaN -> 0 and
// +/-Inf -> edge rules are applied at that scale. Finite coordinates pass through bit-for-bit,
// keeping the sampler's finite path byte-identical.
static inline f32 vtex_uv_clamp_scaled(f32 coord, f32 last) {
    if (std::isnan(coord) || coord <= 0.0f) { // NaN and -Inf collapse to the low edge.
        return 0.0f;
    }
    if (coord >= last) { // Also catches +Inf; the clamped edge is the last texel.
        return last;
    }
    return coord;
}

inline u32 next_random(u64& state) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    const u32 xorshifted = static_cast<u32>(((state >> 18u) ^ state) >> 27u);
    const u32 rotation = static_cast<u32>(state >> 59u);
    return (xorshifted >> rotation) | (xorshifted << ((32u - rotation) & 31u));
}

inline f32 random_unit(u64& state) {
    return static_cast<f32>(next_random(state) >> 8) * (1.0f / 16777216.0f);
}

inline u64 mix_seed(u32 seed) {
    u64 state = static_cast<u64>(seed) * 0x9E3779B97F4A7C15ull + 0xD1B54A32D192ED03ull;
    if (state == 0) {
        state = 0x853C49E6748FEA9Bull;
    }
    return state;
}

// Upper bound on the foliage cell table side (a 4096 m world at a 0.5 m cell would
// otherwise ask for 16k x 16k cells); the grid is only a broad phase.
constexpr u32 kMaxSpan = 4096u;

struct FoliageGrid {
    f32 cell = 1.0f;
    f32 min_x = 0.0f;
    f32 min_z = 0.0f;
    u32 width = 0;
    u32 height = 0;
    std::vector<std::vector<u32>> cells;

    void build(const std::vector<FoliageInstance>& instances, f32 cell_size, f32 half_size) {
        cell = std::isfinite(cell_size) ? max_value(cell_size, 0.25f) : 0.25f;
 // A non-finite or absurd half size used to reach an f32->u32 conversion, which is
 // undefined for a value the target cannot represent, and then sized the cell table
 // squarely: half_size = 4096 m with a 0.5 m cell asked for 16385 * 16385 cells, about
 // 6.4 GB of vectors. Capping the span keeps every index in range (cell_of() clamps into
 // width/height) at the cost of denser cells for very large worlds.
        half_size = std::isfinite(half_size) ? std::fabs(half_size) : 0.0f;
        min_x = -half_size;
        min_z = -half_size;
        const f32 raw_span = std::ceil((half_size * 2.0f) / cell) + 1.0f;
        const u32 span = static_cast<u32>(clamp(raw_span, 1.0f, static_cast<f32>(kMaxSpan)));
        width = span;
        height = span;
        cells.assign(static_cast<usize>(width) * height, {});
        for (u32 index = 0; index < instances.size(); ++index) {
            const auto cell_index = cell_of(instances[index].position);
            cells[static_cast<usize>(cell_index.second) * width + cell_index.first].push_back(
                index);
        }
    }

    [[nodiscard]] std::pair<u32, u32> cell_of(const Vec3& position) const {
 // An unbuilt grid has width 0, and `width - 1` would wrap to 0xFFFFFFFF: the clamp then
 // lets the index run past the empty cell table.
        if (width == 0 || height == 0) {
            return {0u, 0u};
        }
        const u32 x = static_cast<u32>(clamp((position.x - min_x) / cell, 0.0f,
                                             static_cast<f32>(width - 1)));
        const u32 z = static_cast<u32>(clamp((position.z - min_z) / cell, 0.0f,
                                             static_cast<f32>(height - 1)));
        return {x, z};
    }

    [[nodiscard]] bool overlaps(const std::vector<FoliageInstance>& instances,
                                const Vec3& position, f32 radius) const {
        if (width == 0 || height == 0) {
            return false;
        }
        const auto center = cell_of(position);
 // radius / cell is a caller value: negative or non-finite reaches the f32->u32
 // conversion undefined, and a huge one wraps around.
        const f32 raw_reach = std::isfinite(radius) ? std::ceil(std::fabs(radius) / cell) : 0.0f;
        const u32 reach = static_cast<u32>(clamp(raw_reach, 0.0f, static_cast<f32>(width - 1)));
        const f32 radius_sq = radius * radius;
        const u32 x0 = center.first > reach ? center.first - reach : 0u;
        const u32 z0 = center.second > reach ? center.second - reach : 0u;
        const u32 x1 = min_value(center.first + reach, width - 1);
        const u32 z1 = min_value(center.second + reach, height - 1);
        for (u32 z = z0; z <= z1; ++z) {
            for (u32 x = x0; x <= x1; ++x) {
                for (const u32 index : cells[static_cast<usize>(z) * width + x]) {
                    const Vec3 delta = instances[index].position - position;
                    if (delta.x * delta.x + delta.z * delta.z < radius_sq) {
                        return true;
                    }
                }
            }
        }
        return false;
    }
};

void fill_preview_footprint(const LandscapeComponent& landscape, LandscapeBrushPreview& preview,
                            const LandscapeBrushSettings& settings, u32 segments) {
    preview.radius = max_value(settings.radius, 0.05f);
    preview.inner_radius =
        preview.radius * (1.0f - clamp01(settings.falloff));
    const f32 scale = static_cast<f32>(landscape.resolution - 1) / landscape.size_meters;
    const f32 half = landscape.half_size_meters();
    const f32 gx0 = (preview.center.x - preview.radius + half) * scale;
    const f32 gx1 = (preview.center.x + preview.radius + half) * scale;
    const f32 gz0 = (preview.center.z - preview.radius + half) * scale;
    const f32 gz1 = (preview.center.z + preview.radius + half) * scale;
    const i32 last = static_cast<i32>(landscape.resolution) - 1;
    preview.min_x = static_cast<u32>(clamp(static_cast<i32>(std::floor(gx0)), 0, last));
    preview.max_x = static_cast<u32>(clamp(static_cast<i32>(std::ceil(gx1)), 0, last));
    preview.min_y = static_cast<u32>(clamp(static_cast<i32>(std::floor(gz0)), 0, last));
    preview.max_y = static_cast<u32>(clamp(static_cast<i32>(std::ceil(gz1)), 0, last));

    const u32 ring_segments = clamp(segments, 8u, 512u);
    preview.outer_ring = LandscapeEditor::preview_ring(landscape, preview.center, preview.radius,
                                                       ring_segments);
    preview.inner_ring = LandscapeEditor::preview_ring(landscape, preview.center,
                                                       preview.inner_radius, ring_segments);
}

LandscapeBrushPreview preview_at(const LandscapeComponent& landscape, const Vec3& center,
                                 const LandscapeBrushSettings& settings, u32 segments) {
    LandscapeBrushPreview preview;
    preview.valid = landscape.valid();
    if (!preview.valid) {
        return preview;
    }
    f32 grid_x = 0.0f;
    f32 grid_z = 0.0f;
    if (!landscape.world_to_grid(center.x, center.z, grid_x, grid_z)) {
        preview.valid = false;
        return preview;
    }
    preview.center = center;
    preview.normal = landscape.sample_normal(center.x, center.z);
    fill_preview_footprint(landscape, preview, settings, segments);
    return preview;
}

bool apply_layer_paint(LandscapeComponent& landscape, u32 layer, usize index, f32 amount,
                       bool erase) {
    if (layer >= kLandscapeLayerCount) {
        return false;
    }
    const f32 strength = clamp01(amount);
    if (strength <= 0.0f) {
        return false;
    }
    f32& target = landscape.splat[layer][index];
    const f32 before = target;
    const f32 desired = erase ? 0.0f : 1.0f;
    f32 new_target = target + (desired - target) * strength;
 // Painting is monotonic: raising a layer never lowers it, and erasing never raises it.
    new_target = erase ? min_value(new_target, target) : max_value(new_target, target);
    new_target = clamp01(new_target);

 // Redistribute the remainder across the other layers proportionally so the four
 // weights always sum to 1 (the reference keeps per-layer weightmaps normalized the same way).
    f32 others_before = 0.0f;
    for (u32 other = 0; other < kLandscapeLayerCount; ++other) {
        if (other != layer) {
            others_before += landscape.splat[other][index];
        }
    }
    const f32 others_after = 1.0f - new_target;
    u32 last_other = kLandscapeLayerCount;
    for (u32 other = 0; other < kLandscapeLayerCount; ++other) {
        if (other == layer) {
            continue;
        }
        if (others_before > 1.0e-6f) {
            landscape.splat[other][index] =
                landscape.splat[other][index] / others_before * others_after;
        } else {
            landscape.splat[other][index] = others_after / 3.0f;
        }
        last_other = other;
    }
    if (last_other < kLandscapeLayerCount) {
 // Absorb float drift so the invariant is exact.
        f32 sum = new_target;
        for (u32 other = 0; other < kLandscapeLayerCount; ++other) {
            if (other != layer) {
                sum += landscape.splat[other][index];
            }
        }
        landscape.splat[last_other][index] =
            max_value(0.0f, landscape.splat[last_other][index] + (1.0f - sum));
    }
    target = new_target;
    landscape.normalize_texel(index % landscape.resolution,
                             static_cast<u32>(index / landscape.resolution));
    return std::fabs(landscape.splat[layer][index] - before) > 1.0e-6f;
}

struct UndoPatch {
    Entity entity = kInvalidEntity;
    u32 resolution = 0;
    bool has_texels = false;
    u32 min_x = 0;
    u32 min_y = 0;
    u32 max_x = 0;
    u32 max_y = 0;
    std::vector<f32> heights_before;
    std::vector<f32> heights_after;
    std::vector<f32> splat_before;
    std::vector<f32> splat_after;
    bool has_foliage = false;
    std::vector<std::vector<FoliageInstance>> foliage_before;
    std::vector<std::vector<FoliageInstance>> foliage_after;
};

void apply_undo_patch(Scene& scene, const UndoPatch& patch, bool redo) {
    LandscapeComponent* landscape = scene.registry().try_get<LandscapeComponent>(patch.entity);
    if (landscape == nullptr || !landscape->valid() || landscape->resolution != patch.resolution) {
        return;
    }
    if (patch.has_texels) {
        const u32 width = patch.max_x - patch.min_x + 1;
        const u32 height = patch.max_y - patch.min_y + 1;
        const std::vector<f32>& heights =
            redo ? patch.heights_after : patch.heights_before;
        const std::vector<f32>& splat = redo ? patch.splat_after : patch.splat_before;
        usize cursor = 0;
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const usize texel =
                    landscape->index(patch.min_x + x, patch.min_y + y);
                landscape->heights[texel] = heights[cursor];
                for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
                    landscape->splat[layer][texel] =
                        splat[cursor * kLandscapeLayerCount + layer];
                }
                ++cursor;
            }
        }
    }
    if (patch.has_foliage) {
        landscape->foliage_instances =
            redo ? patch.foliage_after : patch.foliage_before;
    }
}

// ---------------------------------------------------------------------------
// Serialization
// ---------------------------------------------------------------------------

struct Writer {
    std::vector<u8>& out;

    void put_u8(u8 value) { out.push_back(value); }
    void put_u16(u16 value) {
        out.push_back(static_cast<u8>(value & 0xFFu));
        out.push_back(static_cast<u8>((value >> 8u) & 0xFFu));
    }
    void put_u32(u32 value) {
        for (u32 shift = 0; shift < 32; shift += 8) {
            out.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void put_f32(f32 value) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        put_u32(bits);
    }
    void put_raw(std::span<const u8> bytes) {
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
};

struct Reader {
    std::span<const u8> in;
    usize cursor = 0;
    bool ok = true;

    [[nodiscard]] usize remaining() const { return cursor <= in.size() ? in.size() - cursor : 0; }
    [[nodiscard]] bool need(usize bytes) {
        if (!ok || remaining() < bytes) {
            ok = false;
            return false;
        }
        return true;
    }
    u8 get_u8() {
        if (!need(1)) {
            return 0;
        }
        return in[cursor++];
    }
    u16 get_u16() {
        if (!need(2)) {
            return 0;
        }
        const u16 value = static_cast<u16>(in[cursor]) |
                          static_cast<u16>(static_cast<u16>(in[cursor + 1]) << 8u);
        cursor += 2;
        return value;
    }
    u32 get_u32() {
        if (!need(4)) {
            return 0;
        }
        u32 value = 0;
        for (u32 shift = 0; shift < 32; shift += 8) {
            value |= static_cast<u32>(in[cursor++]) << shift;
        }
        return value;
    }
    f32 get_f32() {
        const u32 bits = get_u32();
        f32 value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    std::vector<u8> get_raw(usize bytes) {
        if (!need(bytes)) {
            return {};
        }
        std::vector<u8> result(in.begin() + static_cast<isize>(cursor),
                               in.begin() + static_cast<isize>(cursor + bytes));
        cursor += bytes;
        return result;
    }
};

} // namespace

const char* landscape_layer_name(u32 layer) {
 // Must match the renderer splat order: 0 grass/base, 1 rock/slope,
 // 2 dirt/low altitude, 3 snow/high altitude.
    switch (layer) {
    case 0:
        return "Grass";
    case 1:
        return "Rock";
    case 2:
        return "Dirt";
    case 3:
        return "Snow";
    default:
        return "Unknown";
    }
}

const char* landscape_tool_name(LandscapeTool tool) {
    switch (tool) {
    case LandscapeTool::SculptRaise:
        return "Raise";
    case LandscapeTool::SculptLower:
        return "Lower";
    case LandscapeTool::SculptSmooth:
        return "Smooth";
    case LandscapeTool::SculptFlatten:
        return "Flatten";
    case LandscapeTool::PaintLayer:
        return "Paint Layer";
    case LandscapeTool::FoliagePaint:
        return "Foliage Paint";
    case LandscapeTool::FoliageErase:
        return "Foliage Erase";
    }
    return "Unknown";
}

bool landscape_tool_paints_foliage(LandscapeTool tool) {
    return tool == LandscapeTool::FoliagePaint || tool == LandscapeTool::FoliageErase;
}

void LandscapeComponent::reset(u32 res, f32 size, f32 height_scale_meters) {
    resolution = max_value(res, 2u);
    size_meters = max_value(size, 1.0f);
    height_scale = max_value(height_scale_meters, 1.0f);
    const usize count = texel_count();
    heights.assign(count, 0.0f);
    for (auto& layer : splat) {
        layer.assign(count, 0.0f);
    }
    splat[0].assign(count, 1.0f);
    foliage_types.clear();
    foliage_instances.clear();
}

Vec3 LandscapeComponent::world_position(u32 x, u32 y) const noexcept {
    if (resolution == 0u || x >= resolution || y >= resolution ||
        heights.size() < static_cast<usize>(resolution) * resolution) {
        return Vec3{};
    }
    const f32 step = grid_step_meters();
    return Vec3{-half_size_meters() + static_cast<f32>(x) * step,
                heights[index(x, y)] * height_scale,
                -half_size_meters() + static_cast<f32>(y) * step};
}

bool LandscapeComponent::world_to_grid(f32 world_x, f32 world_z, f32& grid_x,
                                       f32& grid_z) const noexcept {
    if (resolution < 2 || size_meters <= 0.0f) {
        return false;
    }
    const f32 half = half_size_meters();
    if (world_x < -half || world_x > half || world_z < -half || world_z > half) {
        return false;
    }
    const f32 scale = static_cast<f32>(resolution - 1) / size_meters;
    grid_x = (world_x + half) * scale;
    grid_z = (world_z + half) * scale;
    return true;
}

f32 LandscapeComponent::sample_height(f32 world_x, f32 world_z) const noexcept {
    if (!valid()) {
        return 0.0f;
    }
    const f32 last = static_cast<f32>(resolution - 1);
    const f32 scale = static_cast<f32>(resolution - 1) / size_meters;
    const f32 gx = clamp((world_x + half_size_meters()) * scale, 0.0f, last);
    const f32 gz = clamp((world_z + half_size_meters()) * scale, 0.0f, last);
    const u32 x0 = min_value(static_cast<u32>(std::floor(gx)), resolution - 1);
    const u32 z0 = min_value(static_cast<u32>(std::floor(gz)), resolution - 1);
    const u32 x1 = min_value(x0 + 1u, resolution - 1);
    const u32 z1 = min_value(z0 + 1u, resolution - 1);
    const f32 tx = gx - static_cast<f32>(x0);
    const f32 tz = gz - static_cast<f32>(z0);
    const f32 top = lerp(heights[index(x0, z0)], heights[index(x1, z0)], tx);
    const f32 bottom = lerp(heights[index(x0, z1)], heights[index(x1, z1)], tx);
    return lerp(top, bottom, tz) * height_scale;
}

Vec3 LandscapeComponent::sample_normal(f32 world_x, f32 world_z) const noexcept {
    const f32 eps = max_value(grid_step_meters() * 0.5f, 0.01f);
    const f32 dx = (sample_height(world_x + eps, world_z) -
                    sample_height(world_x - eps, world_z)) /
                   (2.0f * eps);
    const f32 dz = (sample_height(world_x, world_z + eps) -
                    sample_height(world_x, world_z - eps)) /
                   (2.0f * eps);
    return normalize(Vec3{-dx, 1.0f, -dz});
}

std::array<f32, kLandscapeLayerCount> LandscapeComponent::sample_splat(f32 world_x,
                                                                       f32 world_z) const {
    std::array<f32, kLandscapeLayerCount> result{};
    if (!valid()) {
        result[0] = 1.0f;
        return result;
    }
    const f32 last = static_cast<f32>(resolution - 1);
    const f32 scale = static_cast<f32>(resolution - 1) / size_meters;
    const f32 gx = clamp((world_x + half_size_meters()) * scale, 0.0f, last);
    const f32 gz = clamp((world_z + half_size_meters()) * scale, 0.0f, last);
 // Guard the texel-space coordinates before the integer casts.
    const f32 ux = vtex_uv_clamp_scaled(gx, last);
    const f32 uz = vtex_uv_clamp_scaled(gz, last);
    const u32 x0 = min_value(static_cast<u32>(std::floor(ux)), resolution - 1);
    const u32 z0 = min_value(static_cast<u32>(std::floor(uz)), resolution - 1);
    const u32 x1 = min_value(x0 + 1u, resolution - 1);
    const u32 z1 = min_value(z0 + 1u, resolution - 1);
    const f32 tx = ux - static_cast<f32>(x0);
    const f32 tz = uz - static_cast<f32>(z0);
    f32 total = 0.0f;
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        const auto& weights = splat[layer];
        const f32 top = lerp(weights[index(x0, z0)], weights[index(x1, z0)], tx);
        const f32 bottom = lerp(weights[index(x0, z1)], weights[index(x1, z1)], tx);
        result[layer] = lerp(top, bottom, tz);
        total += result[layer];
    }
    if (total > 1.0e-6f) {
        for (f32& weight : result) {
            weight /= total;
        }
    } else {
        result[0] = 1.0f;
    }
    return result;
}

terrain::PagedHeightfield LandscapeComponent::to_paged_heightfield() const {
    terrain::PagedHeightfield field;
    if (!valid()) {
        return field;
    }
 // The authoring field is normalized [0,1]; the renderer consumes metres. The paged field
 // keeps the same world origin as the component so world-space samples line up exactly.
    std::vector<f32> meters = heights;
    for (f32& value : meters) {
        value *= height_scale;
    }
    (void)field.create_from_samples(resolution, resolution, grid_step_meters(), height_scale,
                                    Vec3{-half_size_meters(), 0.0f, -half_size_meters()}, meters);
    return field;
}

bool LandscapeComponent::from_paged_heightfield(const terrain::PagedHeightfield& field) {
    if (!field.valid()) {
        return false;
    }
    const u32 resolution_x = field.width();
    const u32 resolution_z = field.height();
    if (resolution_x != resolution_z) {
        return false;
    }
    std::vector<f32> meters = field.dense_samples();
    if (meters.size() != static_cast<usize>(resolution_x) * resolution_z) {
        return false;
    }
    reset(resolution_x, field.extent_x(), field.height_scale());
    for (usize index = 0; index < meters.size(); ++index) {
        heights[index] = clamp01(meters[index] / max_value(height_scale, 1.0f));
    }
    return true;
}

void LandscapeComponent::normalize_texel(u32 x, u32 y) noexcept {
    const usize at = index(x, y);
    f32 total = 0.0f;
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        splat[layer][at] = max_value(0.0f, splat[layer][at]);
        total += splat[layer][at];
    }
    if (total <= 1.0e-6f) {
        for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
            splat[layer][at] = layer == 0 ? 1.0f : 0.0f;
        }
        return;
    }
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        splat[layer][at] /= total;
    }
}

std::optional<LandscapeRayHit> raycast_landscape(const LandscapeComponent& landscape,
                                                 const editor::Ray& ray, f32 max_distance) {
    if (!landscape.valid()) {
        return std::nullopt;
    }
    const Vec3 direction = normalize(ray.direction);
    if (length_squared(direction) <= 0.0f) {
        return std::nullopt;
    }

    const f32 half = landscape.half_size_meters();
    const f32 low[3] = {-half, -0.5f, -half};
    const f32 high[3] = {half, landscape.height_scale + 0.5f, half};
    const f32 origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const f32 dir[3] = {direction.x, direction.y, direction.z};

    f32 t_near = 0.0f;
    f32 t_far = max_distance;
    for (u32 axis = 0; axis < 3; ++axis) {
        if (std::fabs(dir[axis]) < 1.0e-8f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return std::nullopt;
            }
            continue;
        }
        const f32 inverse = 1.0f / dir[axis];
        f32 near_t = (low[axis] - origin[axis]) * inverse;
        f32 far_t = (high[axis] - origin[axis]) * inverse;
        if (near_t > far_t) {
            std::swap(near_t, far_t);
        }
        t_near = max_value(t_near, near_t);
        t_far = min_value(t_far, far_t);
        if (t_near > t_far) {
            return std::nullopt;
        }
    }
    if (t_far < 0.0f) {
        return std::nullopt;
    }
    t_near = max_value(t_near, 0.0f);

    const auto hit_at = [&](f32 t) {
        Vec3 position = ray.origin + direction * t;
        const f32 height = landscape.sample_height(position.x, position.z);
        position.y = height;
        LandscapeRayHit hit;
        hit.position = position;
        hit.normal = landscape.sample_normal(position.x, position.z);
        f32 u = 0.0f;
        f32 v = 0.0f;
        (void)landscape.world_to_grid(position.x, position.z, u, v);
        hit.u = u;
        hit.v = v;
        return hit;
    };

    const auto diff_at = [&](f32 t) {
        const Vec3 point = ray.origin + direction * t;
        return point.y - landscape.sample_height(point.x, point.z);
    };

    if (diff_at(t_near) <= 0.0f) {
        return hit_at(t_near);
    }

    const f32 step = max_value(landscape.grid_step_meters() * 0.5f, 0.25f);
    f32 previous = t_near;
    f32 current = t_near;
    for (u32 guard = 0; guard < 2000000u; ++guard) {
        current = min_value(previous + step, t_far);
        if (diff_at(current) <= 0.0f) {
            f32 low_t = previous;
            f32 high_t = current;
            for (u32 iteration = 0; iteration < 24u; ++iteration) {
                const f32 middle = (low_t + high_t) * 0.5f;
                if (diff_at(middle) <= 0.0f) {
                    high_t = middle;
                } else {
                    low_t = middle;
                }
            }
            return hit_at(high_t);
        }
        if (current >= t_far) {
            break;
        }
        previous = current;
    }
    return std::nullopt;
}

f32 landscape_brush_weight(f32 distance_meters, f32 radius, f32 falloff) {
    if (radius <= 0.0f) {
        return 0.0f;
    }
    const f32 normalized_distance = clamp(distance_meters, 0.0f, radius) / radius;
    if (normalized_distance >= 1.0f) {
        return 0.0f;
    }
    const f32 feather = clamp01(falloff);
    const f32 core = 1.0f - feather;
    if (normalized_distance <= core) {
        return 1.0f;
    }
    if (feather <= 1.0e-6f) {
        return 0.0f;
    }
    const f32 t = (normalized_distance - core) / feather;
    const f32 smooth = t * t * (3.0f - 2.0f * t);
    return clamp01(1.0f - smooth);
}

f32 LandscapeBrushPreview::weight_at(f32 world_x, f32 world_z) const noexcept {
    if (!valid || radius <= 0.0f) {
        return 0.0f;
    }
    const f32 dx = world_x - center.x;
    const f32 dz = world_z - center.z;
    const f32 falloff = clamp01(1.0f - inner_radius / radius);
    return landscape_brush_weight(std::sqrt(dx * dx + dz * dz), radius, falloff);
}

LandscapeBrushPreview build_brush_preview(const LandscapeComponent& landscape, const editor::Ray& ray,
                                          const LandscapeBrushSettings& settings,
                                          u32 segments) {
    const std::optional<LandscapeRayHit> hit = raycast_landscape(landscape, ray);
    if (!hit.has_value()) {
        return LandscapeBrushPreview{};
    }
    return preview_at(landscape, hit->position, settings, segments);
}

LandscapeDabResult apply_brush_dab(LandscapeComponent& landscape,
                                   const LandscapeBrushSettings& settings,
                                   const LandscapeBrushPreview& preview) {
    LandscapeDabResult result;
    if (!landscape.valid() || !preview.valid || preview.empty()) {
        return result;
    }

    if (landscape_tool_paints_foliage(settings.tool)) {
        if (settings.foliage_type >= landscape.foliage_types.size()) {
            return result;
        }
        u64 rng = mix_seed(settings.seed ^ static_cast<u32>(preview.center.x * 17.0f) ^
                           static_cast<u32>(preview.center.z * 31.0f));
        if (settings.tool == LandscapeTool::FoliagePaint) {
            result.foliage_added = scatter_foliage_dab(
                landscape, settings.foliage_type, preview.center, preview.radius,
                clamp01(settings.foliage_pressure * settings.strength), rng);
        } else {
            result.foliage_removed =
                erase_foliage_dab(landscape, settings.foliage_type, preview.center,
                                  preview.radius, settings.falloff,
                                  clamp01(settings.strength), rng);
        }
        result.changed = result.foliage_added > 0 || result.foliage_removed > 0;
        return result;
    }

 // Smooth reads the pre-dab neighborhood so the operation does not cascade across
 // texels; only the brush rectangle is copied.
    std::vector<f32> source;
    u32 source_min_x = 0;
    u32 source_min_y = 0;
    u32 source_width = 0;
    u32 source_height = 0;
    if (settings.tool == LandscapeTool::SculptSmooth) {
        source_min_x = preview.min_x > 0 ? preview.min_x - 1 : 0;
        source_min_y = preview.min_y > 0 ? preview.min_y - 1 : 0;
        const u32 source_max_x = min_value(preview.max_x + 1, landscape.resolution - 1);
        const u32 source_max_y = min_value(preview.max_y + 1, landscape.resolution - 1);
        source_width = source_max_x - source_min_x + 1;
        source_height = source_max_y - source_min_y + 1;
        source.resize(static_cast<usize>(source_width) * source_height);
        for (u32 y = 0; y < source_height; ++y) {
            for (u32 x = 0; x < source_width; ++x) {
                source[static_cast<usize>(y) * source_width + x] =
                    landscape.heights[landscape.index(source_min_x + x, source_min_y + y)];
            }
        }
    }
    const auto source_at = [&](u32 x, u32 y) {
        const u32 clamped_x = clamp(x, 0u, landscape.resolution - 1);
        const u32 clamped_y = clamp(y, 0u, landscape.resolution - 1);
        return source[static_cast<usize>(clamped_y - source_min_y) * source_width +
                      (clamped_x - source_min_x)];
    };

    const f32 step = landscape.grid_step_meters();
    const f32 half = landscape.half_size_meters();
    for (u32 y = preview.min_y; y <= preview.max_y; ++y) {
        const f32 world_z = -half + static_cast<f32>(y) * step;
        for (u32 x = preview.min_x; x <= preview.max_x; ++x) {
            const f32 world_x = -half + static_cast<f32>(x) * step;
            const f32 weight = preview.weight_at(world_x, world_z);
            if (weight <= 0.0f) {
                continue;
            }
            ++result.texels;
            const usize texel = landscape.index(x, y);
            f32& height = landscape.heights[texel];
            const f32 previous = height;
            const f32 amount = clamp01(weight * settings.strength);
            switch (settings.tool) {
            case LandscapeTool::SculptRaise:
                height = clamp01(height + weight * settings.strength * kSculptStep);
                break;
            case LandscapeTool::SculptLower:
                height = clamp01(height - weight * settings.strength * kSculptStep);
                break;
            case LandscapeTool::SculptSmooth: {
                f32 total = 0.0f;
                for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
                    for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                        const i32 sample_x = clamp(static_cast<i32>(x) + offset_x, 0,
                                                   static_cast<i32>(landscape.resolution) - 1);
                        const i32 sample_y = clamp(static_cast<i32>(y) + offset_y, 0,
                                                   static_cast<i32>(landscape.resolution) - 1);
                        total += source_at(static_cast<u32>(sample_x),
                                           static_cast<u32>(sample_y));
                    }
                }
                const f32 average = total / 9.0f;
                height = clamp01(lerp(height, average, amount));
                break;
            }
            case LandscapeTool::SculptFlatten:
                height = clamp01(lerp(height, settings.flatten_height, amount));
                break;
            case LandscapeTool::PaintLayer:
                if (apply_layer_paint(landscape, settings.layer, texel, amount,
                                      settings.invert)) {
                    result.changed = true;
                }
                break;
            case LandscapeTool::FoliagePaint:
            case LandscapeTool::FoliageErase:
                break;
            }
            if (settings.tool != LandscapeTool::PaintLayer &&
                std::fabs(height - previous) > 1.0e-7f) {
                result.changed = true;
            }
        }
    }
    return result;
}

u32 scatter_foliage_dab(LandscapeComponent& landscape, u32 type_index, const Vec3& center,
                        f32 radius, f32 pressure, u64& rng_state) {
    if (!landscape.valid() || type_index >= landscape.foliage_types.size() || radius <= 0.0f) {
        return 0;
    }
    const FoliageType& type = landscape.foliage_types[type_index];
    const f32 area = kPi * radius * radius;
    const f32 desired_float =
        area * max_value(type.density, 0.0f) * clamp01(pressure) / (1000.0f * 1000.0f);
    u32 desired = 0;
    if (desired_float >= 1.0f) {
        desired = static_cast<u32>(std::lround(desired_float));
    } else if (random_unit(rng_state) < desired_float) {
 // the reference allows a single instance with a random chance when the brush is smaller
 // than the density.
        desired = 1;
    }
    if (desired == 0) {
        return 0;
    }

    std::vector<FoliageInstance>& instances = landscape.foliage_instances[type_index];
    const f32 min_radius = max_value(type.min_radius, 0.0f);
    u32 added = 0;
    for (u32 attempt = 0; attempt < desired; ++attempt) {
 // Uniform point in the brush disc: Ru uniform, Rv uniform inside the chord.
        const f32 ru = 2.0f * random_unit(rng_state) - 1.0f;
        const f32 rv = (2.0f * random_unit(rng_state) - 1.0f) *
                       std::sqrt(max_value(1.0f - ru * ru, 0.0f));
        const f32 world_x = center.x + ru * radius;
        const f32 world_z = center.z + rv * radius;
        f32 grid_x = 0.0f;
        f32 grid_z = 0.0f;
        if (!landscape.world_to_grid(world_x, world_z, grid_x, grid_z)) {
            continue;
        }
        Vec3 position{world_x, landscape.sample_height(world_x, world_z), world_z};
        bool overlapping = false;
        if (min_radius > 0.0f) {
            const f32 radius_sq = min_radius * min_radius;
            for (const FoliageInstance& instance : instances) {
                const Vec3 delta = instance.position - position;
                if (delta.x * delta.x + delta.z * delta.z < radius_sq) {
                    overlapping = true;
                    break;
                }
            }
        }
        if (overlapping) {
            continue;
        }
        FoliageInstance instance;
        instance.position = position;
        instance.yaw = random_unit(rng_state) * kTwoPi;
        instance.scale = lerp(type.min_scale, type.max_scale, random_unit(rng_state));
        instances.push_back(instance);
        ++added;
    }
    return added;
}

u32 erase_foliage_dab(LandscapeComponent& landscape, u32 type_index, const Vec3& center,
                      f32 radius, f32 falloff, f32 strength, u64& rng_state) {
    if (!landscape.valid() || type_index >= landscape.foliage_instances.size()) {
        return 0;
    }
    std::vector<FoliageInstance>& instances = landscape.foliage_instances[type_index];
    const f32 amount = clamp01(strength);
    u32 removed = 0;
    usize index = 0;
    while (index < instances.size()) {
        const Vec3 delta = instances[index].position - center;
        const f32 distance = std::sqrt(delta.x * delta.x + delta.z * delta.z);
        const f32 weight = landscape_brush_weight(distance, radius, falloff);
        if (weight > 0.0f && random_unit(rng_state) < weight * amount) {
            instances[index] = instances.back();
            instances.pop_back();
            ++removed;
            continue;
        }
        ++index;
    }
    return removed;
}

u32 fill_foliage(LandscapeComponent& landscape, u32 type_index, u32 count, u64 seed) {
    if (!landscape.valid() || type_index >= landscape.foliage_types.size() || count == 0) {
        return 0;
    }
    const FoliageType& type = landscape.foliage_types[type_index];
    std::vector<FoliageInstance>& instances = landscape.foliage_instances[type_index];
    const f32 half = landscape.half_size_meters() - type.min_radius;
    if (half <= 0.0f) {
        return 0;
    }
    FoliageGrid grid;
    grid.build(instances, max_value(type.min_radius * 2.0f, 0.5f), landscape.half_size_meters());
    u64 rng = mix_seed(seed);
    const u32 attempt_limit = count * 64u + 1024u;
    u32 added = 0;
    for (u32 attempt = 0; attempt < attempt_limit && added < count; ++attempt) {
        const f32 world_x = (random_unit(rng) * 2.0f - 1.0f) * half;
        const f32 world_z = (random_unit(rng) * 2.0f - 1.0f) * half;
        const Vec3 position{world_x, landscape.sample_height(world_x, world_z), world_z};
        if (type.min_radius > 0.0f &&
            grid.overlaps(instances, position, type.min_radius)) {
            continue;
        }
        FoliageInstance instance;
        instance.position = position;
        instance.yaw = random_unit(rng) * kTwoPi;
        instance.scale = lerp(type.min_scale, type.max_scale, random_unit(rng));
        const u32 new_index = static_cast<u32>(instances.size());
        instances.push_back(instance);
        grid.cells[static_cast<usize>(grid.cell_of(position).second) * grid.width +
                   grid.cell_of(position).first]
            .push_back(new_index);
        ++added;
    }
    return added;
}

std::vector<u8> encode_landscape(const LandscapeComponent& landscape) {
    std::vector<u8> payload;
    if (!landscape.valid()) {
        return payload;
    }
    Writer writer{payload};
    writer.put_u32(kLandscapeFormatVersion);
    writer.put_u32(landscape.resolution);
    writer.put_f32(landscape.size_meters);
    writer.put_f32(landscape.height_scale);

    writer.put_u32(static_cast<u32>(landscape.foliage_types.size()));
    for (const FoliageType& type : landscape.foliage_types) {
        writer.put_u32(static_cast<u32>(type.mesh.size()));
        writer.put_raw(std::span<const u8>(reinterpret_cast<const u8*>(type.mesh.data()),
                                       type.mesh.size()));
        writer.put_f32(type.density);
        writer.put_f32(type.min_radius);
        writer.put_f32(type.min_scale);
        writer.put_f32(type.max_scale);
    }

    const terrain::PagedHeightfield field = landscape.to_paged_heightfield();
    const std::vector<u8> page_blob = field.serialize();
    if (page_blob.empty() || page_blob.size() > static_cast<usize>(1) << 30u) {
        return {};
    }
    writer.put_u32(static_cast<u32>(page_blob.size()));
    writer.put_raw(page_blob);

    writer.put_u32(static_cast<u32>(landscape.heights.size() * kLandscapeLayerCount));
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        for (const f32 weight : landscape.splat[layer]) {
            writer.put_u8(static_cast<u8>(std::lround(clamp01(weight) * 255.0f)));
        }
    }

    for (u32 type = 0; type < landscape.foliage_types.size(); ++type) {
        const auto& instances = landscape.foliage_instances[type];
        writer.put_u32(static_cast<u32>(instances.size()));
        for (const FoliageInstance& instance : instances) {
            writer.put_f32(instance.position.x);
            writer.put_f32(instance.position.y);
            writer.put_f32(instance.position.z);
            writer.put_f32(instance.yaw);
            writer.put_f32(instance.scale);
        }
    }
    return payload;
}

bool decode_landscape(LandscapeComponent& landscape, std::span<const u8> payload) {
    Reader reader{payload};
    const u32 version = reader.get_u32();
    if (!reader.ok || (version != 1u && version != kLandscapeFormatVersion)) {
        return false;
    }
    const bool paged_heights = version >= 2u;
    LandscapeComponent decoded;
    decoded.resolution = reader.get_u32();
    decoded.size_meters = reader.get_f32();
    decoded.height_scale = reader.get_f32();
    if (!reader.ok || decoded.resolution < 2 ||
        decoded.resolution > kMaxSerializedResolution || decoded.size_meters <= 0.0f ||
        decoded.height_scale <= 0.0f) {
        return false;
    }
    const usize texel_count = decoded.texel_count();

    const u32 type_count = reader.get_u32();
    if (!reader.ok || type_count > kMaxSerializedTypes) {
        return false;
    }
    decoded.foliage_types.reserve(type_count);
    for (u32 type = 0; type < type_count; ++type) {
        const u32 name_size = reader.get_u32();
        if (!reader.ok || name_size > 4096u) {
            return false;
        }
        const std::vector<u8> name = reader.get_raw(name_size);
        FoliageType foliage_type;
        if (!name.empty()) {
            foliage_type.mesh.assign(reinterpret_cast<const char*>(name.data()), name.size());
        }
        foliage_type.density = reader.get_f32();
        foliage_type.min_radius = reader.get_f32();
        foliage_type.min_scale = reader.get_f32();
        foliage_type.max_scale = reader.get_f32();
        if (!reader.ok) {
            return false;
        }
        decoded.foliage_types.push_back(std::move(foliage_type));
    }

    decoded.heights.resize(texel_count);
    if (paged_heights) {
        const u32 blob_size = reader.get_u32();
        if (!reader.ok || blob_size == 0 || blob_size > static_cast<u32>(1) << 30u ||
            reader.remaining() < blob_size) {
            return false;
        }
        const std::vector<u8> blob = reader.get_raw(blob_size);
        terrain::PagedHeightfield field;
        if (!field.deserialize(blob) || field.width() != decoded.resolution ||
            field.height() != decoded.resolution) {
            return false;
        }
        const std::vector<f32> meters = field.dense_samples();
        if (meters.size() != texel_count) {
            return false;
        }
        const f32 inverse_scale = 1.0f / max_value(decoded.height_scale, 1.0f);
        for (usize index = 0; index < texel_count; ++index) {
            decoded.heights[index] = clamp01(meters[index] * inverse_scale);
        }
    } else {
        const u32 height_count = reader.get_u32();
        if (!reader.ok || height_count != texel_count) {
            return false;
        }
        for (usize index = 0; index < texel_count; ++index) {
            decoded.heights[index] = static_cast<f32>(reader.get_u16()) / 65535.0f;
        }
    }
    const u32 splat_count = reader.get_u32();
    if (!reader.ok || splat_count != texel_count * kLandscapeLayerCount) {
        return false;
    }
    for (auto& layer : decoded.splat) {
        layer.resize(texel_count);
    }
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        for (usize index = 0; index < texel_count; ++index) {
            decoded.splat[layer][index] = static_cast<f32>(reader.get_u8()) / 255.0f;
        }
    }
    for (usize index = 0; index < texel_count; ++index) {
        decoded.normalize_texel(static_cast<u32>(index % decoded.resolution),
                                static_cast<u32>(index / decoded.resolution));
    }

    decoded.foliage_instances.resize(type_count);
    for (u32 type = 0; type < type_count; ++type) {
        const u32 instance_count = reader.get_u32();
        if (!reader.ok || instance_count > kMaxSerializedInstances ||
            reader.remaining() < static_cast<usize>(instance_count) * 20u) {
            return false;
        }
        auto& instances = decoded.foliage_instances[type];
        instances.resize(instance_count);
        for (FoliageInstance& instance : instances) {
            instance.position.x = reader.get_f32();
            instance.position.y = reader.get_f32();
            instance.position.z = reader.get_f32();
            instance.yaw = reader.get_f32();
            instance.scale = reader.get_f32();
        }
        if (!reader.ok) {
            return false;
        }
    }
    if (!reader.ok || reader.remaining() != 0 || !decoded.valid()) {
        return false;
    }
    landscape = std::move(decoded);
    return true;
}

SceneComponentCodec make_landscape_codec(Scene& scene) {
    SceneComponentCodec codec;
    codec.name = "LandscapeComponent";
    codec.version = kLandscapeFormatVersion;
    codec.save = [&scene](Entity entity, std::vector<u8>& payload) {
        const LandscapeComponent* landscape =
            scene.registry().try_get<LandscapeComponent>(entity);
        if (landscape == nullptr) {
            return false;
        }
        payload = encode_landscape(*landscape);
        return !payload.empty();
    };
    codec.load = [&scene](Entity entity, std::span<const u8> payload) {
        if (!scene.registry().valid(entity)) {
            return false;
        }
        LandscapeComponent landscape;
        if (!decode_landscape(landscape, payload)) {
            return false;
        }
        scene.registry().emplace_or_replace<LandscapeComponent>(entity, std::move(landscape));
        return true;
    };
    return codec;
}

LandscapeEditor::LandscapeEditor(Scene& scene, editor::UndoStack& undo,
                                 editor::SceneDocument& document)
    : scene_(scene), undo_(undo), document_(document) {}

void LandscapeEditor::remember_target(Entity entity) noexcept {
    if (!scene_.registry().valid(entity)) {
        return;
    }
    for (Entity tracked : tracked_targets_) {
        if (tracked == entity) {
            return;
        }
    }
    tracked_targets_.push_back(entity);
}

void LandscapeEditor::forget_target(Entity entity) noexcept {
    for (usize index = 0; index < tracked_targets_.size(); ++index) {
        if (tracked_targets_[index] != entity) {
            continue;
        }
        tracked_targets_.erase(tracked_targets_.begin() +
                               static_cast<std::vector<Entity>::difference_type>(index));
        return;
    }
}

void LandscapeEditor::notify_cleanup(LandscapeCleanupEvent event, Entity entity) noexcept {
    if (guard_.observer != nullptr) {
        guard_.observer(event, entity);
    }
}

void LandscapeEditor::abandon_stale_stroke(Entity stale_target) noexcept {
 // No undo record and no dirty publication: the snapshot belongs to a target the
 // editor is walking away from, so restoring it would corrupt the new target.
    stroke_active_ = false;
    before_ = LandscapeComponent{};
    touched_ = false;
    foliage_changed_ = false;
    dirty_empty_ = true;
    dirty_min_x_ = 0;
    dirty_min_y_ = 0;
    dirty_max_x_ = 0;
    dirty_max_y_ = 0;
    preview_ = LandscapeBrushPreview{};
    stroke_owner_ = kInvalidEntity;
    forget_target(stale_target);
}

void LandscapeEditor::deactivate_dead_target() noexcept {
    abandon_stale_stroke(target_);
    editing_ = false;
    target_ = kInvalidEntity;
}



// the four state-machine entry points and a dead non-owning landscape is only counted.
bool LandscapeEditor::check_target_cleanup() noexcept {
    if (!guard_.enabled) {
        return true;
    }
    bool owning_dead = false;
    for (usize index = 0; index < tracked_targets_.size();) {
        const Entity tracked = tracked_targets_[index];
        if (scene_.registry().valid(tracked)) {
            ++index;
            continue;
        }
        tracked_targets_.erase(tracked_targets_.begin() +
                               static_cast<std::vector<Entity>::difference_type>(index));
        if (tracked == target_) {
            deactivate_dead_target();
            ++guard_.target_cleanups;
            notify_cleanup(LandscapeCleanupEvent::TargetCleanup, tracked);
            owning_dead = true;
        } else {
 // Owning-target-only: a dead landscape that is not the current target must
 // never disturb an active stroke.
            ++guard_.ignored_foreign_cleanups;
            notify_cleanup(LandscapeCleanupEvent::IgnoredForeignCleanup, tracked);
        }
    }
    return !owning_dead && scene_.registry().valid(target_);
}

void LandscapeEditor::set_target(Entity entity) noexcept {
    if (guard_.enabled) {
        if (entity == target_) {
            return; // same-target retarget is a no-op under the guard
        }
        if (stroke_active_) {
            const Entity stale = target_;
            abandon_stale_stroke(stale);
            ++guard_.guarded_retargets;
            notify_cleanup(LandscapeCleanupEvent::GuardedRetarget, stale);
        }
    }
    target_ = entity;
    preview_ = LandscapeBrushPreview{};
    remember_target(entity);
}

LandscapeComponent* LandscapeEditor::component() noexcept { return target_component(); }

const LandscapeComponent* LandscapeEditor::component() const noexcept {
    return scene_.registry().try_get<LandscapeComponent>(target_);
}

LandscapeComponent* LandscapeEditor::target_component() noexcept {
    return scene_.registry().try_get<LandscapeComponent>(target_);
}

Entity LandscapeEditor::create_landscape(u32 resolution, f32 size_meters, f32 height_scale,
                                         std::string name) {
    LandscapeComponent* existing = target_component();
    if (existing != nullptr) {
        existing->reset(resolution, size_meters, height_scale);
        preview_ = LandscapeBrushPreview{};
        mark_dirty();
        return target_;
    }

    Entity entity = target_;
    if (!scene_.registry().valid(entity)) {
        entity = scene_.create_with_transform();
        scene_.transforms().set_local(entity, Vec3::zero(), Quat::identity(), Vec3::one());
        scene_.registry().emplace<NameComponent>(entity, NameComponent{std::move(name)});
    }
    LandscapeComponent landscape;
    landscape.reset(resolution, size_meters, height_scale);
    scene_.registry().emplace_or_replace<LandscapeComponent>(entity, std::move(landscape));
    target_ = entity;
    preview_ = LandscapeBrushPreview{};
    remember_target(entity);
    mark_dirty();
    return entity;
}

bool LandscapeEditor::has_landscape() const noexcept {
    const LandscapeComponent* landscape = component();
    return landscape != nullptr && landscape->valid();
}

bool LandscapeEditor::update_preview(const editor::Ray& ray, u32 segments) {
    if (!check_target_cleanup()) {
        preview_ = LandscapeBrushPreview{};
        return false;
    }
    const LandscapeComponent* landscape = component();
    if (landscape == nullptr || !landscape->valid()) {
        preview_ = LandscapeBrushPreview{};
        return false;
    }
    preview_ = build_brush_preview(*landscape, ray, brush_, segments);
    return preview_.valid;
}

bool LandscapeEditor::begin_stroke() {
    if (!check_target_cleanup()) {
        return false;
    }
    LandscapeComponent* landscape = target_component();
    if (landscape == nullptr || !landscape->valid() || !preview_.valid) {
        return false;
    }
    before_ = *landscape;
    stroke_active_ = true;
    stroke_owner_ = target_;
    touched_ = false;
    foliage_changed_ = false;
    dirty_empty_ = true;
    dab_index_ = 0;
    brush_.flatten_height =
        clamp01(preview_.center.y / max_value(landscape->height_scale, 1.0f));
    return true;
}

bool LandscapeEditor::apply_stroke(const editor::Ray& ray) {
    if (!check_target_cleanup()) {
        return false;
    }
    if (!stroke_active_) {
        return false;
    }
    if (!update_preview(ray)) {
        return false;
    }
    return apply_dab_at(preview_.center);
}

bool LandscapeEditor::apply_dab_at(const Vec3& world_center) {
    LandscapeComponent* landscape = target_component();
    if (!stroke_active_ || landscape == nullptr || !landscape->valid()) {
        return false;
    }
    LandscapeBrushPreview preview =
        preview_at(*landscape, world_center, brush_, 48);
    if (!preview.valid) {
        return false;
    }
    preview_ = preview;
    LandscapeBrushSettings settings = brush_;
    settings.seed ^= static_cast<u32>(dab_index_ * 0x9E3779B9u);
    const LandscapeDabResult result = apply_brush_dab(*landscape, settings, preview);
    if (result.changed) {
        touched_ = true;
    }
    if (result.foliage_added > 0 || result.foliage_removed > 0) {
        touched_ = true;
        foliage_changed_ = true;
    }
    if (!preview.empty() && !landscape_tool_paints_foliage(settings.tool)) {
        if (dirty_empty_) {
            dirty_min_x_ = preview.min_x;
            dirty_min_y_ = preview.min_y;
            dirty_max_x_ = preview.max_x;
            dirty_max_y_ = preview.max_y;
            dirty_empty_ = false;
        } else {
            dirty_min_x_ = min_value(dirty_min_x_, preview.min_x);
            dirty_min_y_ = min_value(dirty_min_y_, preview.min_y);
            dirty_max_x_ = max_value(dirty_max_x_, preview.max_x);
            dirty_max_y_ = max_value(dirty_max_y_, preview.max_y);
        }
    }
    ++dab_index_;
    return result.changed || result.foliage_added > 0 || result.foliage_removed > 0;
}

bool LandscapeEditor::end_stroke() {
    if (!check_target_cleanup()) {
        return false;
    }
    if (!stroke_active_) {
        return false;
    }
    stroke_active_ = false;
    if (!touched_) {
        before_ = LandscapeComponent{};
        stroke_owner_ = kInvalidEntity;
        return false;
    }
    record_undo(target_, before_);
    before_ = LandscapeComponent{};
    stroke_owner_ = kInvalidEntity;
    mark_dirty();
    return true;
}

bool LandscapeEditor::cancel_stroke() {
    if (!check_target_cleanup()) {
        return false;
    }
    if (!stroke_active_) {
        return false;
    }
    LandscapeComponent* landscape = target_component();
    const bool restored = landscape != nullptr && before_.valid();
    if (restored) {
 *landscape = before_;
    }
    stroke_active_ = false;
    stroke_owner_ = kInvalidEntity;
    before_ = LandscapeComponent{};
    touched_ = false;
    foliage_changed_ = false;
    dirty_empty_ = true;
    return restored;
}

void LandscapeEditor::record_undo(Entity entity, const LandscapeComponent& before) {
    const LandscapeComponent* after = scene_.registry().try_get<LandscapeComponent>(entity);
    if (after == nullptr || !after->valid() || !before.valid() ||
        before.resolution != after->resolution) {
        return;
    }
    auto patch = std::make_shared<UndoPatch>();
    patch->entity = entity;
    patch->resolution = after->resolution;

    if (!dirty_empty_) {
        patch->has_texels = true;
        patch->min_x = dirty_min_x_;
        patch->min_y = dirty_min_y_;
        patch->max_x = dirty_max_x_;
        patch->max_y = dirty_max_y_;
        const u32 width = dirty_max_x_ - dirty_min_x_ + 1;
        const u32 height = dirty_max_y_ - dirty_min_y_ + 1;
        const usize texels = static_cast<usize>(width) * height;
        patch->heights_before.reserve(texels);
        patch->heights_after.reserve(texels);
        patch->splat_before.reserve(texels * kLandscapeLayerCount);
        patch->splat_after.reserve(texels * kLandscapeLayerCount);
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const usize texel = after->index(dirty_min_x_ + x, dirty_min_y_ + y);
                patch->heights_before.push_back(before.heights[texel]);
                patch->heights_after.push_back(after->heights[texel]);
                for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
                    patch->splat_before.push_back(before.splat[layer][texel]);
                    patch->splat_after.push_back(after->splat[layer][texel]);
                }
            }
        }
    }

    if (foliage_changed_) {
        patch->has_foliage = true;
        patch->foliage_before = before.foliage_instances;
        patch->foliage_after = after->foliage_instances;
    }

    std::string name = "Landscape ";
    if (!patch->has_texels && patch->has_foliage) {
        name += "Foliage";
    } else {
        name += landscape_tool_paints_foliage(brush_.tool)
                    ? (brush_.tool == LandscapeTool::FoliageErase ? "Erase" : "Foliage")
                    : (brush_.tool == LandscapeTool::PaintLayer ? "Paint" : "Sculpt");
    }
    Scene* scene = &scene_;
    undo_.record(
        std::move(name),
        [scene, patch]() { apply_undo_patch(*scene, *patch, false); },
        [scene, patch]() { apply_undo_patch(*scene, *patch, true); });
}

void LandscapeEditor::mark_dirty() {
    if (guard_.enabled) {
        ++guard_.dirty_updates;
    }
    document_.mark_dirty();
}

u32 LandscapeEditor::add_foliage_type(FoliageType type) {
    LandscapeComponent* landscape = target_component();
    if (landscape == nullptr || !landscape->valid()) {
        return 0;
    }
    landscape->foliage_types.push_back(std::move(type));
    landscape->foliage_instances.emplace_back();
    mark_dirty();
    return static_cast<u32>(landscape->foliage_types.size() - 1);
}

u32 LandscapeEditor::fill_foliage_type(u32 type_index, u32 count) {
    LandscapeComponent* landscape = target_component();
 // Gate OFF keeps v1 parity (any stroke_active_ latch blocks Fill). Under the gate
 // only a stroke that really belongs to the current, valid target blocks it; a stale
 // latch left by a legacy retarget is ignored.
    const bool blocking_stroke = guard_.enabled
                                     ? (stroke_active_ && stroke_owner_ == target_ &&
                                        scene_.registry().valid(target_))
                                     : stroke_active_;
    if (landscape == nullptr || !landscape->valid() || blocking_stroke ||
        type_index >= landscape->foliage_types.size()) {
        return 0;
    }
    const LandscapeComponent before = *landscape;
    const u32 added = fill_foliage(*landscape, type_index, count, brush_.seed);
    if (added == 0) {
        return 0;
    }
    const bool previous_foliage = foliage_changed_;
    const bool previous_empty = dirty_empty_;
    foliage_changed_ = true;
    dirty_empty_ = true;
    record_undo(target_, before);
    foliage_changed_ = previous_foliage;
    dirty_empty_ = previous_empty;
    mark_dirty();
    return added;
}

usize LandscapeEditor::foliage_count() const {
    const LandscapeComponent* landscape = component();
    if (landscape == nullptr) {
        return 0;
    }
    usize total = 0;
    for (const auto& instances : landscape->foliage_instances) {
        total += instances.size();
    }
    return total;
}

usize LandscapeEditor::foliage_count(u32 type_index) const {
    const LandscapeComponent* landscape = component();
    if (landscape == nullptr || type_index >= landscape->foliage_instances.size()) {
        return 0;
    }
    return landscape->foliage_instances[type_index].size();
}

std::vector<Vec3> LandscapeEditor::preview_ring(const LandscapeComponent& landscape,
                                                const Vec3& center, f32 radius, u32 segments) {
    std::vector<Vec3> ring;
    if (!landscape.valid() || radius <= 0.0f) {
        return ring;
    }
    const u32 count = clamp(segments, 3u, 512u);
    ring.reserve(count + 1u);
    for (u32 index = 0; index <= count; ++index) {
        const f32 angle =
            kTwoPi * static_cast<f32>(index) / static_cast<f32>(count);
        const f32 world_x = center.x + std::cos(angle) * radius;
        const f32 world_z = center.z + std::sin(angle) * radius;
        ring.push_back(Vec3{world_x, landscape.sample_height(world_x, world_z), world_z});
    }
    return ring;
}

} // namespace whale
