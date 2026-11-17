#include "whale/renderer/Decal.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace whale::renderer {
namespace {


constexpr Vec3 kUnitCorners[8] = {
    {-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {-0.5f, 0.5f, -0.5f}, {0.5f, 0.5f, -0.5f},
    {-0.5f, -0.5f, 0.5f},  {0.5f, -0.5f, 0.5f},  {-0.5f, 0.5f, 0.5f},  {0.5f, 0.5f, 0.5f},
};

[[nodiscard]] bool exceeds_max_distance(f32 distance, f32 radius, f32 max_distance) {
    if (max_distance <= 0.0f) {
        return false;
    }
    return distance - radius > max_distance;
}

[[nodiscard]] f32 fade_at(f32 distance, const DecalDesc& decal) {
    if (decal.max_distance <= 0.0f || decal.fade_distance <= 0.0f) {
        return 1.0f;
    }
    return std::clamp((decal.max_distance - distance) / decal.fade_distance, 0.0f, 1.0f);
}

} // namespace

Mat4 decal_to_world(const DecalDesc& decal) {
    return decal.transform * Mat4::scale(decal.size);
}

Mat4 decal_world_to_local(const DecalDesc& decal) {
    return decal_to_world(decal).inverse();
}

AABB decal_bounds(const DecalDesc& decal) {
    const Mat4 to_world = decal_to_world(decal);
    AABB bounds;
    for (const Vec3& corner : kUnitCorners) {
        bounds.expand(to_world.transform_point(corner));
    }
    return bounds;
}

f32 decal_radius(const DecalDesc& decal) {
    const Vec3 half = decal.size * 0.5f;
    return length(half);
}

bool decal_contains_local(const DecalDesc& decal, const Vec3& local) {
    if (decal.volume == DecalVolume::Sphere) {
        return dot(local, local) <= 0.25f;
    }
    return local.x >= -0.5f && local.x <= 0.5f && local.y >= -0.5f && local.y <= 0.5f &&
           local.z >= -0.5f && local.z <= 0.5f;
}

Vec2 decal_local_uv(const Vec3& local) {
    return {local.x + 0.5f, local.y + 0.5f};
}

usize collect_decals(std::span<const DecalDesc> decals, const Vec3& camera_position,
                     const Frustum& frustum, std::span<DecalDraw> out) {
    if (out.empty()) {
        return 0;
    }

    usize count = 0;
    for (const DecalDesc& decal : decals) {
        if (!decal.visible || decal.size.x <= 0.0f || decal.size.y <= 0.0f ||
            decal.size.z <= 0.0f) {
            continue;
        }

        const AABB bounds = decal_bounds(decal);
        if (!bounds.is_valid() || !frustum.intersects(bounds)) {
            continue;
        }

        const Vec3 center = bounds.center();
        const f32 distance = length(center - camera_position);
        const f32 radius = decal_radius(decal);
        if (exceeds_max_distance(distance, radius, decal.max_distance)) {
            continue;
        }
        const f32 fade = fade_at(distance, decal);
        if (fade <= 0.0f) {
            continue;
        }

        DecalDraw& draw = out[count++];
        draw.desc = decal;
        draw.decal_to_world = decal_to_world(decal);
        draw.world_to_decal = draw.decal_to_world.inverse();
        draw.bounds = bounds;
        draw.center = center;
        draw.distance = distance;
        draw.fade = fade;
        if (count == out.size()) {
            break;
        }
    }

    std::stable_sort(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(count),
                     [](const DecalDraw& a, const DecalDraw& b) {
                         if (a.desc.sort_order != b.desc.sort_order) {
                             return a.desc.sort_order < b.desc.sort_order;
                         }
                         return a.distance > b.distance;
                     });
    return count;
}

// --- scene-extension batching (opt-in CPU subset) ------------------------------------------------
// See Decal.h for the provenance note and the exact 64-bit key layout. This section adds new
// functions only; collect_decals() and DecalPass::record() above/below are unchanged.

namespace {

constexpr u64 kFnvOffset = 14695981039346656037ull;
constexpr u64 kFnvPrime = 1099511628211ull;

void hash_bytes(u64& hash, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize i = 0; i < size; ++i) {
        hash ^= static_cast<u64>(bytes[i]);
        hash *= kFnvPrime;
    }
}

template <typename T>
void hash_value(u64& hash, const T& value) {
    hash_bytes(hash, &value, sizeof(T));
}

// Determinant of the upper-left 3x3 of a column-major affine matrix.
[[nodiscard]] f32 affine_determinant(const Mat4& m) {
    return m.m[0] * (m.m[5] * m.m[10] - m.m[9] * m.m[6]) -
           m.m[4] * (m.m[1] * m.m[10] - m.m[9] * m.m[2]) +
           m.m[8] * (m.m[1] * m.m[6] - m.m[5] * m.m[2]);
}

[[nodiscard]] bool decal_survives_scene_filter(const DecalDesc& decal) {
    return decal.visible && decal.size.x > 0.0f && decal.size.y > 0.0f && decal.size.z > 0.0f;
}

[[nodiscard]] DecalSceneDesc resolve_scene_desc(const DecalDesc& decal,
                                                std::span<const DecalSceneDesc> scene,
                                                usize index) {
    DecalSceneDesc resolved = index < scene.size() ? scene[index] : DecalSceneDesc{};
    // Geometry always comes from the caller's DecalDesc array, never from the parallel metadata.
    resolved.desc = decal;
    if (resolved.stable_id == 0) {
        resolved.stable_id = decal_stable_id(decal);
    }
    return resolved;
}

[[nodiscard]] u64 scene_content_hash(const DecalSceneDesc& scene) {
    u64 hash = decal_stable_id(scene.desc);
    hash_value(hash, scene.stable_id);
    hash_value(hash, scene.effective_material_id);
    hash_value(hash, scene.group_id);
    hash_value(hash, scene.draw_in_game);
    hash_value(hash, scene.draw_in_editor);
    hash_value(hash, scene.owner_see);
    hash_value(hash, scene.individually_addressed);
    hash_value(hash, scene.non_batchable);
    hash_value(hash, scene.remaining_lifetime);
    return hash;
}

} // namespace

f32 decal_transform_determinant(const DecalDesc& decal) {
    return affine_determinant(decal_to_world(decal));
}

bool decal_is_mirrored(const DecalDesc& decal) {
    return decal_transform_determinant(decal) < 0.0f;
}

u64 decal_stable_id(const DecalDesc& decal) {
    // FNV-1a over the meaningful scalar fields. Whale requires little-endian, so raw float/enum
    // bytes are stable. No addresses, no indices: identical content gives an identical id.
    u64 hash = kFnvOffset;
    hash_bytes(hash, decal.transform.m, sizeof(decal.transform.m));
    hash_value(hash, decal.size.x);
    hash_value(hash, decal.size.y);
    hash_value(hash, decal.size.z);
    hash_value(hash, decal.volume);
    hash_value(hash, decal.atlas_rect.x);
    hash_value(hash, decal.atlas_rect.y);
    hash_value(hash, decal.atlas_rect.z);
    hash_value(hash, decal.atlas_rect.w);
    hash_value(hash, decal.tint.x);
    hash_value(hash, decal.tint.y);
    hash_value(hash, decal.tint.z);
    hash_value(hash, decal.tint.w);
    hash_value(hash, decal.roughness);
    hash_value(hash, decal.metallic);
    hash_value(hash, decal.normal_strength);
    hash_value(hash, decal.max_distance);
    hash_value(hash, decal.fade_distance);
    hash_value(hash, decal.sort_order);
    hash_value(hash, decal.visible);
    return hash;
}

DecalBatchKey make_decal_batch_key(const DecalSceneDesc& scene) {
    DecalBatchKey key;
    const u32 material = std::min(scene.effective_material_id, DecalBatchKey::kMaterialMax);
    const u32 group = std::min(scene.group_id, DecalBatchKey::kGroupMax);
    const u32 sort = std::min(scene.desc.sort_order, DecalBatchKey::kSortMax);
    key.value = static_cast<u64>(material) |
                (static_cast<u64>(group) << 16) |
                (static_cast<u64>(sort) << 28);
    if (scene.draw_in_game) {
        key.value |= DecalBatchKey::kDrawInGame;
    }
    if (scene.draw_in_editor) {
        key.value |= DecalBatchKey::kDrawInEditor;
    }
    if (decal_is_mirrored(scene.desc)) {
        key.value |= DecalBatchKey::kMirrored;
    }
    if (scene.non_batchable) {
        key.value |= DecalBatchKey::kNonBatchable;
    }
    return key;
}

DecalBatchResult build_decal_batches(std::span<const DecalDesc> decals,
                                     std::span<const DecalSceneDesc> scene) {
    DecalBatchResult result;
    if (decals.empty()) {
        return result;
    }

    struct Item {
        DecalSceneDesc scene{};
        DecalBatchKey key{};
        u64 stable_id = 0;
        u64 content_hash = 0;
        bool mirrored = false;
        bool singleton = false;
    };

    std::vector<Item> items;
    items.reserve(decals.size());
    for (usize index = 0; index < decals.size(); ++index) {
        if (!decal_survives_scene_filter(decals[index])) {
            continue;
        }
        Item item;
        item.scene = resolve_scene_desc(decals[index], scene, index);
        item.key = make_decal_batch_key(item.scene);
        item.stable_id = item.scene.stable_id;
        item.content_hash = scene_content_hash(item.scene);
        item.mirrored = decal_is_mirrored(decals[index]);
        // Exclusion happens BEFORE grouping: an owner-see decal can never share a group.
        item.singleton = item.scene.owner_see || item.scene.individually_addressed ||
                         item.scene.non_batchable;
        items.push_back(std::move(item));
    }
    if (items.empty()) {
        return result;
    }

    // Canonical stream: key first, then pointer-free stable id. A final content hash keeps the
    // order total even if a caller supplies duplicate ids. Input order is never consulted.
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.key.value != b.key.value) {
            return a.key.value < b.key.value;
        }
        if (a.stable_id != b.stable_id) {
            return a.stable_id < b.stable_id;
        }
        return a.content_hash < b.content_hash;
    });

    result.decal_count = items.size();
    result.stable_id_min = items.front().stable_id;
    result.stable_id_max = items.front().stable_id;
    for (const Item& item : items) {
        if (item.mirrored) {
            ++result.mirrored_count;
        }
        result.stable_id_min = std::min(result.stable_id_min, item.stable_id);
        result.stable_id_max = std::max(result.stable_id_max, item.stable_id);
    }

    constexpr usize kNoBatch = static_cast<usize>(-1);
    usize open_normal = kNoBatch;
    for (Item& item : items) {
        DecalBatchRecord record;
        record.stable_id = item.stable_id;
        record.scene = std::move(item.scene);
        record.mirrored = item.mirrored;
        record.singleton = item.singleton;

        if (item.singleton) {
            DecalBatch batch;
            batch.key = item.key;
            batch.records.push_back(std::move(record));
            result.batches.push_back(std::move(batch));
            ++result.singleton_count;
            continue;
        }
        if (open_normal != kNoBatch && result.batches[open_normal].key == item.key) {
            result.batches[open_normal].records.push_back(std::move(record));
            continue;
        }
        DecalBatch batch;
        batch.key = item.key;
        batch.records.push_back(std::move(record));
        result.batches.push_back(std::move(batch));
        open_normal = result.batches.size() - 1;
    }
    return result;
}

std::vector<u64> DecalViewList::decal_ids() const {
    std::vector<u64> ids;
    ids.reserve(records.size());
    for (const DecalViewRecord& record : records) {
        ids.push_back(record.stable_id);
    }
    return ids;
}

DecalViewList build_view_independent_decal_list(std::span<const DecalDesc> decals,
                                                std::span<const DecalSceneDesc> scene,
                                                const DecalFrameState* view) {
    // Intentionally unused: membership must not depend on camera position or frustum.
    (void)view;

    DecalViewList list;
    if (decals.empty()) {
        return list;
    }

    struct Entry {
        DecalViewRecord record{};
        u64 content_hash = 0;
    };
    std::vector<Entry> entries;
    entries.reserve(decals.size());
    for (usize index = 0; index < decals.size(); ++index) {
        if (!decal_survives_scene_filter(decals[index])) {
            continue;
        }
        const DecalSceneDesc resolved = resolve_scene_desc(decals[index], scene, index);
        Entry entry;
        entry.record.stable_id = resolved.stable_id;
        entry.record.max_distance = decals[index].max_distance;
        entry.record.fade_distance = decals[index].fade_distance;
        entry.record.remaining_lifetime = resolved.remaining_lifetime;
        entry.record.mirrored = decal_is_mirrored(decals[index]);
        entry.content_hash = scene_content_hash(resolved);
        entries.push_back(std::move(entry));
    }

    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.record.stable_id != b.record.stable_id) {
            return a.record.stable_id < b.record.stable_id;
        }
        return a.content_hash < b.content_hash;
    });
    list.records.reserve(entries.size());
    for (Entry& entry : entries) {
        list.records.push_back(std::move(entry.record));
    }
    return list;
}

bool decal_unmirror_transform(const Mat4& world, DecalMirrorCorrection& out) {
    const f32 determinant = affine_determinant(world);
    if (!(determinant < -1.0e-8f)) {
        // Unmirrored or degenerate: nothing to correct.
        return false;
    }
    // Pull the reflection out of the primitive so the stored primitive has positive determinant.
    // Composing it back reproduces `world` exactly (reflection squared is identity), so the final
    // transform carries the original negative determinant and face culling is unchanged.
    out.instance_correction = Mat4::scale({-1.0f, 1.0f, 1.0f});
    out.unmirrored_primitive = world * out.instance_correction;
    return true;
}

bool decal_mirrored_primitive_with_unmirrored_instance(const Mat4& world,
                                                       DecalMirroredPrimitiveResult& out) {
    if (!(affine_determinant(world) < -1.0e-8f)) {
        return false;
    }
    // diag(-1,-1,1) is its own inverse and has positive determinant. Multiplying by it twice is
    // exact in floating point, so the shared primitive stays mirrored while the instance record
    // is unmirrored and the composed matrix is bit-for-bit the original world transform.
    const Mat4 pair_flip = Mat4::scale({-1.0f, -1.0f, 1.0f});
    out.mirrored_primitive = world * pair_flip;
    out.unmirrored_instance = pair_flip;
    return true;
}

// --- atlas -------------------------------------------------------------------------------------

DecalAtlasLayout DecalAtlasLayout::grid(u32 cell_count, u32 cell_size, f32 inset_pixels) {
    DecalAtlasLayout layout;
    layout.cell_size = cell_size;
    layout.inset_pixels = inset_pixels;
    if (cell_count == 0 || cell_size == 0) {
        layout.columns = 0;
        layout.rows = 0;
        return layout;
    }
    const u32 columns = static_cast<u32>(
        std::ceil(std::sqrt(static_cast<f64>(cell_count))));
    layout.columns = std::max(1u, columns);
    layout.rows = (cell_count + layout.columns - 1) / layout.columns;
    return layout;
}

Vec4 DecalAtlasLayout::rect(u32 index) const {
    if (columns == 0 || rows == 0 || cell_size == 0) {
        return {0.0f, 0.0f, 1.0f, 1.0f};
    }
    const u32 column = index % columns;
    const u32 row = index / columns;
    const f32 atlas_width = static_cast<f32>(width());
    const f32 atlas_height = static_cast<f32>(height());
    const f32 inset = std::clamp(inset_pixels, 0.0f, static_cast<f32>(cell_size) * 0.5f);
    const f32 left = static_cast<f32>(column) * static_cast<f32>(cell_size) + inset;
    const f32 top = static_cast<f32>(row) * static_cast<f32>(cell_size) + inset;
    const f32 right = static_cast<f32>(column + 1) * static_cast<f32>(cell_size) - inset;
    const f32 bottom = static_cast<f32>(row + 1) * static_cast<f32>(cell_size) - inset;
    return {left / atlas_width, top / atlas_height,
            (right - left) / atlas_width, (bottom - top) / atlas_height};
}

DecalAtlasImage pack_decal_atlas(u32 cell_size, std::span<const DecalAtlasSource> cells) {
    DecalAtlasImage image;
    if (cell_size == 0 || cells.empty()) {
        return image;
    }

    image.layout = DecalAtlasLayout::grid(static_cast<u32>(cells.size()), cell_size);
    image.width = image.layout.width();
    image.height = image.layout.height();
    image.rgba.assign(static_cast<usize>(image.width) * image.height * 4u, 0u);

    for (usize index = 0; index < cells.size(); ++index) {
        const DecalAtlasSource& source = cells[index];
        if (source.rgba == nullptr || source.width == 0 || source.height == 0) {
            continue;
        }
        const u32 column = static_cast<u32>(index) % image.layout.columns;
        const u32 row = static_cast<u32>(index) / image.layout.columns;
        for (u32 y = 0; y < cell_size; ++y) {
            const u32 sy = std::min(source.height - 1,
                                    (y * source.height) / cell_size);
            for (u32 x = 0; x < cell_size; ++x) {
                const u32 sx = std::min(source.width - 1, (x * source.width) / cell_size);
                const usize source_offset =
                    (static_cast<usize>(sy) * source.width + sx) * 4u;
                const usize dest_offset =
                    (static_cast<usize>(row * cell_size + y) * image.width +
                     (column * cell_size + x)) *
                    4u;
                image.rgba[dest_offset + 0] = source.rgba[source_offset + 0];
                image.rgba[dest_offset + 1] = source.rgba[source_offset + 1];
                image.rgba[dest_offset + 2] = source.rgba[source_offset + 2];
                image.rgba[dest_offset + 3] = source.rgba[source_offset + 3];
            }
        }
    }
    return image;
}

std::vector<u8> height_to_normal(u32 width, u32 height, std::span<const u8> height_rgba,
                                 f32 strength) {
    std::vector<u8> normals;
    if (width == 0 || height == 0 || height_rgba.size() < static_cast<usize>(width) * height * 4u) {
        return normals;
    }
    normals.assign(static_cast<usize>(width) * height * 4u, 0u);

    const auto texel_height = [&](u32 x, u32 y) -> f32 {
        const usize offset = (static_cast<usize>(y) * width + x) * 4u;
        return static_cast<f32>(height_rgba[offset]) * (1.0f / 255.0f);
    };
    const auto wrap = [](i64 value, u32 size) -> u32 {
        const i64 signed_size = static_cast<i64>(size);
        i64 wrapped = value % signed_size;
        if (wrapped < 0) {
            wrapped += signed_size;
        }
        return static_cast<u32>(wrapped);
    };

    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const f32 dx = (texel_height(wrap(static_cast<i64>(x) + 1, width), y) -
                            texel_height(wrap(static_cast<i64>(x) - 1, width), y)) *
                           0.5f * strength;
            const f32 dy = (texel_height(x, wrap(static_cast<i64>(y) + 1, height)) -
                            texel_height(x, wrap(static_cast<i64>(y) - 1, height))) *
                           0.5f * strength;
            Vec3 normal = normalize(Vec3{-dx, -dy, 1.0f});
            const usize offset = (static_cast<usize>(y) * width + x) * 4u;
            normals[offset + 0] = static_cast<u8>(std::lround(
                std::clamp(normal.x * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
            normals[offset + 1] = static_cast<u8>(std::lround(
                std::clamp(normal.y * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
            normals[offset + 2] = static_cast<u8>(std::lround(
                std::clamp(normal.z * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
            normals[offset + 3] = 255u;
        }
    }
    return normals;
}

DecalAtlasImage pack_decal_normal_atlas(u32 cell_size, std::span<const DecalAtlasSource> cells,
                                        f32 strength) {
    std::vector<std::vector<u8>> converted;
    converted.reserve(cells.size());
    for (const DecalAtlasSource& source : cells) {
        if (source.rgba == nullptr || source.width == 0 || source.height == 0) {
            converted.emplace_back();
            continue;
        }
        converted.push_back(height_to_normal(
            source.width, source.height,
            std::span<const u8>(source.rgba,
                                static_cast<usize>(source.width) * source.height * 4u),
            strength));
    }

    std::vector<DecalAtlasSource> normal_cells;
    normal_cells.reserve(cells.size());
    for (usize index = 0; index < cells.size(); ++index) {
        DecalAtlasSource cell;
        cell.rgba = converted[index].empty() ? nullptr : converted[index].data();
        cell.width = converted[index].empty() ? 0 : cells[index].width;
        cell.height = converted[index].empty() ? 0 : cells[index].height;
        normal_cells.push_back(cell);
    }
    return pack_decal_atlas(cell_size, normal_cells);
}

// --- GPU ---------------------------------------------------------------------------------------

} // namespace whale::renderer

