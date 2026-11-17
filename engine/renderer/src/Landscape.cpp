#include "whale/renderer/Landscape.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer {
namespace {

constexpr f32 kSkirtDepth = 1.5f;

f32 smoothstep01(f32 value) {
    const f32 t = clamp(value, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

u32 clamp_lod_step(u32 quads, u32 requested) {
    u32 step = std::min(requested == 0 ? 1u : requested, kLandscapeMaxLodStep);
    while (step > 1 && (quads % step) != 0) {
        --step;
    }
    return std::max(1u, step);
}

f32 brush_falloff(f32 distance, f32 radius) {
    if (radius <= kEpsilon || distance >= radius) {
        return 0.0f;
    }
    const f32 t = 1.0f - distance / radius;
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

LandscapeDesc default_landscape_desc() {
    LandscapeDesc desc;
    desc.layers[0].color = Vec4{0.55f, 0.66f, 0.38f, 0.92f}; // grass / base
    desc.layers[0].uv_scale = Vec2{1.0f, 1.0f};
    desc.layers[1].color = Vec4{0.48f, 0.46f, 0.43f, 0.86f}; // rock / slope
    desc.layers[1].uv_scale = Vec2{0.55f, 0.55f};
    desc.layers[2].color = Vec4{0.45f, 0.34f, 0.22f, 0.94f}; // dirt / low altitude
    desc.layers[2].uv_scale = Vec2{1.35f, 1.35f};
    desc.layers[3].color = Vec4{0.90f, 0.93f, 0.97f, 0.72f}; // snow / high altitude
    desc.layers[3].uv_scale = Vec2{0.40f, 0.40f};
    return desc;
}

void SplatMap::create(u32 width, u32 height) {
    width_ = width;
    height_ = height;
    weights_.assign(static_cast<usize>(width) * height * 4, 0);
    clear();
}

void SplatMap::clear(u32 default_layer) {
    if (!valid()) {
        return;
    }
    std::fill(weights_.begin(), weights_.end(), static_cast<u8>(0));
    const u32 layer = std::min(default_layer, kLandscapeLayerCount - 1);
    for (usize index = 0; index < static_cast<usize>(width_) * height_; ++index) {
        weights_[index * 4 + layer] = 255;
    }
}

Vec4 SplatMap::weights_at(u32 x, u32 z) const {
    if (!valid()) {
        return Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const u32 clamped_x = std::min(x, width_ - 1);
    const u32 clamped_z = std::min(z, height_ - 1);
    const usize offset = (static_cast<usize>(clamped_z) * width_ + clamped_x) * 4;
    const f32 inverse = 1.0f / 255.0f;
    Vec4 value{
        static_cast<f32>(weights_[offset + 0]) * inverse, static_cast<f32>(weights_[offset + 1]) * inverse,
        static_cast<f32>(weights_[offset + 2]) * inverse, static_cast<f32>(weights_[offset + 3]) * inverse};
    const f32 sum = value.x + value.y + value.z + value.w;
    if (sum > kEpsilon) {
        value = value * (1.0f / sum);
    } else {
        value = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return value;
}

void SplatMap::set_weights(u32 x, u32 z, const Vec4& weights) {
    if (!valid() || x >= width_ || z >= height_) {
        return;
    }
    const auto finite_or_zero = [](f32 channel) {
        return std::isfinite(channel) ? std::max(channel, 0.0f) : 0.0f;
    };
    Vec4 value{finite_or_zero(weights.x), finite_or_zero(weights.y), finite_or_zero(weights.z),
               finite_or_zero(weights.w)};
    const f32 sum = value.x + value.y + value.z + value.w;
    if (sum <= kEpsilon) {
        value = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    } else {
        value = value * (1.0f / sum);
    }
    const usize offset = (static_cast<usize>(z) * width_ + x) * 4;
    const auto encode = [](f32 channel) {
        return static_cast<u8>(clamp(std::lround(channel * 255.0f), 0L, 255L));
    };
    const u8 encoded[4] = {encode(value.x), encode(value.y), encode(value.z), encode(value.w)};
    u32 total = static_cast<u32>(encoded[0]) + encoded[1] + encoded[2] + encoded[3];
    if (total == 0) {
        weights_[offset + 0] = 255;
        weights_[offset + 1] = 0;
        weights_[offset + 2] = 0;
        weights_[offset + 3] = 0;
        return;
    }
    // Fix rounding drift on the dominant channel so the stored texel sums to 255 exactly.
    u32 dominant = 0;
    for (u32 i = 1; i < 4; ++i) {
        if (encoded[i] > encoded[dominant]) {
            dominant = i;
        }
    }
    i32 correction = 255 - static_cast<i32>(total);
    i32 adjusted = static_cast<i32>(encoded[dominant]) + correction;
    adjusted = std::clamp(adjusted, 0, 255);
    for (u32 i = 0; i < 4; ++i) {
        weights_[offset + i] = i == dominant ? static_cast<u8>(adjusted) : encoded[i];
    }
}

Vec4 SplatMap::sample(f32 grid_x, f32 grid_z) const {
    if (!valid()) {
        return Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 x = clamp(grid_x, 0.0f, static_cast<f32>(width_ - 1));
    const f32 z = clamp(grid_z, 0.0f, static_cast<f32>(height_ - 1));
    const u32 x0 = std::min(static_cast<u32>(x), width_ - 1);
    const u32 z0 = std::min(static_cast<u32>(z), height_ - 1);
    const u32 x1 = std::min(x0 + 1, width_ - 1);
    const u32 z1 = std::min(z0 + 1, height_ - 1);
    const f32 fx = x - static_cast<f32>(x0);
    const f32 fz = z - static_cast<f32>(z0);
    const Vec4 a = weights_at(x0, z0);
    const Vec4 b = weights_at(x1, z0);
    const Vec4 c = weights_at(x0, z1);
    const Vec4 d = weights_at(x1, z1);
    const Vec4 top = a + (b - a) * fx;
    const Vec4 bottom = c + (d - c) * fx;
    return top + (bottom - top) * fz;
}

void SplatMap::classify_from_heightfield(const Heightfield& heightfield) {
    if (!valid() || !heightfield.valid() || heightfield.width() != width_ ||
        heightfield.height() != height_) {
        return;
    }
    const f32 span = std::max(heightfield.max_height() - heightfield.min_height(), kEpsilon);
    for (u32 z = 0; z < height_; ++z) {
        for (u32 x = 0; x < width_; ++x) {
            const Vec3 normal = heightfield.normal_at_sample(static_cast<f32>(x), static_cast<f32>(z));
            const f32 altitude = (heightfield.at_sample(x, z) - heightfield.min_height()) / span;
            const f32 slope = clamp((0.92f - normal.y) / 0.55f, 0.0f, 1.0f);
            const f32 snow =
                smoothstep01((altitude - 0.62f) / 0.28f) * smoothstep01((normal.y - 0.55f) / 0.35f);
            const f32 dirt = smoothstep01((altitude - 0.18f) / 0.30f) * (1.0f - snow);
            const f32 rock = smoothstep01((slope - 0.22f) / 0.55f);
            const f32 grass = std::max(0.05f, 1.0f - rock) * (1.0f - snow);
            set_weights(x, z, Vec4{grass, rock * 1.25f, dirt * 0.55f, snow * 1.40f});
        }
    }
}

bool SplatMap::paint_weight(f32 grid_x, f32 grid_z, f32 radius, f32 strength, u32 layer) {
    if (!valid() || radius <= kEpsilon || strength <= 0.0f || layer >= kLandscapeLayerCount) {
        return false;
    }
    const i32 min_x = std::max(0, static_cast<i32>(std::floor(grid_x - radius)));
    const i32 max_x = std::min(static_cast<i32>(width_) - 1, static_cast<i32>(std::ceil(grid_x + radius)));
    const i32 min_z = std::max(0, static_cast<i32>(std::floor(grid_z - radius)));
    const i32 max_z = std::min(static_cast<i32>(height_) - 1, static_cast<i32>(std::ceil(grid_z + radius)));
    bool changed = false;
    for (i32 z = min_z; z <= max_z; ++z) {
        for (i32 x = min_x; x <= max_x; ++x) {
            const f32 dx = static_cast<f32>(x) - grid_x;
            const f32 dz = static_cast<f32>(z) - grid_z;
            const f32 falloff = brush_falloff(std::sqrt(dx * dx + dz * dz), radius);
            if (falloff <= 0.0f) {
                continue;
            }
            Vec4 weights = weights_at(static_cast<u32>(x), static_cast<u32>(z));
            f32 channels[4] = {weights.x, weights.y, weights.z, weights.w};
            const f32 old_target = channels[layer];
            const f32 target = clamp(old_target + strength * falloff, 0.0f, 1.0f);
            const f32 remaining_old = 1.0f - old_target;
            const f32 remaining_new = 1.0f - target;
            if (remaining_old <= kEpsilon) {
                const f32 share = remaining_new / 3.0f;
                for (u32 i = 0; i < 4; ++i) {
                    channels[i] = i == layer ? target : share;
                }
            } else {
                const f32 scale = remaining_new / remaining_old;
                for (u32 i = 0; i < 4; ++i) {
                    if (i != layer) {
                        channels[i] *= scale;
                    }
                }
                channels[layer] = target;
            }
            set_weights(static_cast<u32>(x), static_cast<u32>(z),
                        Vec4{channels[0], channels[1], channels[2], channels[3]});
            changed = changed || std::fabs(target - old_target) > 1.0e-5f;
        }
    }
    return changed;
}

bool Landscape::create(const LandscapeDesc& desc) {
    if (desc.chunks_x == 0 || desc.chunks_z == 0 || desc.chunk_size <= 0.0f || desc.quads_per_chunk < 2 ||
        (desc.quads_per_chunk % 2) != 0) {
        WHALE_LOG_ERROR("landscape", "invalid landscape description");
        return false;
    }

    desc_ = desc;
    streamer_.reset();
    heightfield_.detach_page_provider();
    const u32 samples_x = desc_.chunks_x * desc_.quads_per_chunk + 1;
    const u32 samples_z = desc_.chunks_z * desc_.quads_per_chunk + 1;
    const f32 spacing = desc_.chunk_size / static_cast<f32>(desc_.quads_per_chunk);
    terrain::HeightfieldCreateInfo height_info;
    height_info.width = samples_x;
    height_info.height = samples_z;
    height_info.spacing = spacing;
    height_info.height_scale = desc_.height_scale;
    height_info.origin = desc_.origin;
    if (!heightfield_.create(height_info)) {
        WHALE_LOG_ERROR("landscape", "failed to create the paged heightfield");
        return false;
    }
    heightfield_.set_edge_copy_guard(true);
    splat_.create(samples_x, samples_z);
    splat_.clear(0);
    return true;
}

void Landscape::generate_demo(u32 seed) {
    if (!valid()) {
        return;
    }
    heightfield_.generate_fbm(seed, desc_.height_scale);
    splat_.classify_from_heightfield(heightfield_);
}

void Landscape::destroy() {
    streamer_.reset();
    desc_ = LandscapeDesc{};
    heightfield_ = Heightfield{};
    splat_ = SplatMap{};
}

Vec3 Landscape::chunk_origin(u32 chunk_x, u32 chunk_z) const {
    return Vec3{desc_.origin.x + static_cast<f32>(chunk_x) * desc_.chunk_size, desc_.origin.y,
                desc_.origin.z + static_cast<f32>(chunk_z) * desc_.chunk_size};
}

AABB Landscape::chunk_bounds(u32 chunk_x, u32 chunk_z) const {
    AABB bounds;
    if (!valid() || chunk_x >= desc_.chunks_x || chunk_z >= desc_.chunks_z) {
        return bounds;
    }
    const u32 first_x = chunk_x * desc_.quads_per_chunk;
    const u32 first_z = chunk_z * desc_.quads_per_chunk;
    f32 min_height = std::numeric_limits<f32>::max();
    f32 max_height = std::numeric_limits<f32>::lowest();
    for (u32 z = first_z; z <= first_z + desc_.quads_per_chunk; ++z) {
        for (u32 x = first_x; x <= first_x + desc_.quads_per_chunk; ++x) {
            const f32 value = heightfield_.at_sample(x, z);
            min_height = std::min(min_height, value);
            max_height = std::max(max_height, value);
        }
    }
    const Vec3 origin = chunk_origin(chunk_x, chunk_z);
    bounds.min = Vec3{origin.x, origin.y + min_height - kSkirtDepth, origin.z};
    bounds.max = Vec3{origin.x + desc_.chunk_size, origin.y + max_height, origin.z + desc_.chunk_size};
    return bounds;
}

AABB Landscape::world_bounds() const {
    if (!valid()) {
        return AABB{};
    }
    return AABB::from_min_max(
        Vec3{desc_.origin.x, desc_.origin.y + heightfield_.min_height() - kSkirtDepth, desc_.origin.z},
        Vec3{desc_.origin.x + total_size_x(), desc_.origin.y + heightfield_.max_height(),
             desc_.origin.z + total_size_z()});
}

terrain::TerrainSample Landscape::sample_terrain(f32 world_x, f32 world_z) const {
    if (!valid()) {
        return terrain::TerrainSample{};
    }
    return heightfield_.sample_terrain(world_x, world_z);
}

f32 Landscape::height_at(f32 world_x, f32 world_z) const {
    if (!valid()) {
        return desc_.origin.y;
    }
    return heightfield_.sample_height(world_x, world_z);
}

Vec3 Landscape::normal_at(f32 world_x, f32 world_z) const {
    if (!valid()) {
        return Vec3::unit_y();
    }
    return heightfield_.sample_normal(world_x, world_z);
}

Vec4 Landscape::splat_at(f32 world_x, f32 world_z) const {
    if (!valid()) {
        return Vec4{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 grid_x = (world_x - desc_.origin.x) / heightfield_.spacing();
    const f32 grid_z = (world_z - desc_.origin.z) / heightfield_.spacing();
    return splat_.sample(grid_x, grid_z);
}

bool Landscape::contains(f32 world_x, f32 world_z) const {
    if (!valid()) {
        return false;
    }
    return world_x >= desc_.origin.x && world_x <= desc_.origin.x + total_size_x() &&
           world_z >= desc_.origin.z && world_z <= desc_.origin.z + total_size_z();
}

TerrainMesh Landscape::build_chunk_mesh(u32 chunk_x, u32 chunk_z, u32 lod_step) const {
    TerrainMesh mesh;
    mesh.chunk_x = chunk_x;
    mesh.chunk_z = chunk_z;
    if (!valid() || chunk_x >= desc_.chunks_x || chunk_z >= desc_.chunks_z) {
        return mesh;
    }

    const u32 step = clamp_lod_step(desc_.quads_per_chunk, lod_step);
    mesh.lod_step = step;
    const u32 quads = desc_.quads_per_chunk;
    const u32 edge_vertices = quads / step;
    const u32 side = edge_vertices + 1;
    const u32 first_x = chunk_x * quads;
    const u32 first_z = chunk_z * quads;
    const Vec3 origin = chunk_origin(chunk_x, chunk_z);
    const f32 tile_metres = 2.0f; // uv is authored in 2 m tiles; layer uv_scale refines it

    mesh.vertices.reserve(static_cast<usize>(side) * side + static_cast<usize>(side) * 4);
    mesh.indices.reserve(static_cast<usize>(edge_vertices) * edge_vertices * 6 +
                         static_cast<usize>(edge_vertices) * 4 * 6);

    for (u32 j = 0; j < side; ++j) {
        for (u32 i = 0; i < side; ++i) {
            const u32 grid_x = first_x + i * step;
            const u32 grid_z = first_z + j * step;
            TerrainVertex vertex;
            vertex.position = Vec3{origin.x + static_cast<f32>(i * step) * heightfield_.spacing(),
                                   origin.y + heightfield_.at_sample(grid_x, grid_z),
                                   origin.z + static_cast<f32>(j * step) * heightfield_.spacing()};
            vertex.normal = heightfield_.normal_at_sample(static_cast<f32>(grid_x), static_cast<f32>(grid_z));
            vertex.uv =
                Vec2{static_cast<f32>(i * step) / static_cast<f32>(quads) * desc_.chunk_size / tile_metres,
                     static_cast<f32>(j * step) / static_cast<f32>(quads) * desc_.chunk_size / tile_metres};
            vertex.splat = splat_.sample(static_cast<f32>(grid_x), static_cast<f32>(grid_z));
            mesh.bounds.expand(vertex.position);
            mesh.vertices.push_back(vertex);
        }
    }

    for (u32 j = 0; j < edge_vertices; ++j) {
        for (u32 i = 0; i < edge_vertices; ++i) {
            const u32 v00 = j * side + i;
            const u32 v10 = v00 + 1;
            const u32 v01 = v00 + side;
            const u32 v11 = v01 + 1;
            // Counter-clockwise when viewed from +Y. The sample disables back-face culling for
            // terrain so a flipped chunk (negative viewport height) still shades correctly.
            mesh.indices.push_back(v00);
            mesh.indices.push_back(v01);
            mesh.indices.push_back(v11);
            mesh.indices.push_back(v00);
            mesh.indices.push_back(v11);
            mesh.indices.push_back(v10);
        }
    }

    // Fill the LOD cracks with a vertical skirt around the chunk perimeter. The skirt samples
    // the same border heights as the neighbour; its depth only has to exceed the largest height
    // difference between LOD 0 and LOD 8 inside one quad.
    std::vector<u32> edge;
    edge.reserve(static_cast<usize>(edge_vertices) * 4);
    for (u32 i = 0; i < side; ++i) {
        edge.push_back(i); // bottom
    }
    for (u32 j = 1; j < side; ++j) {
        edge.push_back(j * side + (side - 1)); // right
    }
    for (u32 i = side - 1; i-- > 0;) {
        edge.push_back((side - 1) * side + i); // top, reversed
    }
    for (u32 j = side - 1; j-- > 1;) {
        edge.push_back(j * side); // left, reversed
    }

    const u32 skirt_base = static_cast<u32>(mesh.vertices.size());
    for (usize index = 0; index < edge.size(); ++index) {
        TerrainVertex skirt = mesh.vertices[edge[index]];
        skirt.position.y -= kSkirtDepth;
        mesh.bounds.expand(skirt.position);
        mesh.vertices.push_back(skirt);
    }
    for (u32 index = 0; index < static_cast<u32>(edge.size()); ++index) {
        const u32 next = (index + 1) % static_cast<u32>(edge.size());
        const u32 a = edge[index];
        const u32 b = edge[next];
        const u32 sa = skirt_base + index;
        const u32 sb = skirt_base + next;
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(sb);
        mesh.indices.push_back(a);
        mesh.indices.push_back(sb);
        mesh.indices.push_back(sa);
    }

    return mesh;
}

TerrainMesh Landscape::build_page_mesh(u32 level, u32 page_x, u32 page_z) const {
    TerrainMesh mesh;
    mesh.chunk_x = page_x;
    mesh.chunk_z = page_z;
    mesh.lod_step = 1u << level;
    if (!valid() || level >= heightfield_.level_count()) {
        return mesh;
    }
    const u32 page_cells = heightfield_.page_quads() << level;
    const f32 node_step = heightfield_.spacing() * static_cast<f32>(1u << level);
    const f32 node_origin_x = desc_.origin.x + static_cast<f32>(page_x * page_cells) * heightfield_.spacing();
    const f32 node_origin_z = desc_.origin.z + static_cast<f32>(page_z * page_cells) * heightfield_.spacing();
    const f32 max_x = desc_.origin.x + heightfield_.extent_x();
    const f32 max_z = desc_.origin.z + heightfield_.extent_z();
    const u32 side = heightfield_.page_quads() + 1u;
    const f32 tile_metres = 2.0f;

    mesh.vertices.reserve(static_cast<usize>(side) * side + static_cast<usize>(side) * 4);
    mesh.indices.reserve(static_cast<usize>(side - 1u) * (side - 1u) * 6 + static_cast<usize>(side) * 4 * 6);

    for (u32 j = 0; j < side; ++j) {
        for (u32 i = 0; i < side; ++i) {
            const f32 world_x = std::min(node_origin_x + static_cast<f32>(i) * node_step, max_x);
            const f32 world_z = std::min(node_origin_z + static_cast<f32>(j) * node_step, max_z);
            const terrain::TerrainSample sample = heightfield_.sample_terrain(world_x, world_z);
            TerrainVertex vertex;
            vertex.position = Vec3{world_x, sample.height, world_z};
            vertex.normal = sample.normal;
            vertex.uv =
                Vec2{(world_x - desc_.origin.x) / tile_metres, (world_z - desc_.origin.z) / tile_metres};
            vertex.splat = splat_.sample((world_x - desc_.origin.x) / heightfield_.spacing(),
                                         (world_z - desc_.origin.z) / heightfield_.spacing());
            mesh.bounds.expand(vertex.position);
            mesh.vertices.push_back(vertex);
        }
    }

    for (u32 j = 0; j + 1u < side; ++j) {
        for (u32 i = 0; i + 1u < side; ++i) {
            const u32 v00 = j * side + i;
            const u32 v10 = v00 + 1u;
            const u32 v01 = v00 + side;
            const u32 v11 = v01 + 1u;
            mesh.indices.push_back(v00);
            mesh.indices.push_back(v01);
            mesh.indices.push_back(v11);
            mesh.indices.push_back(v00);
            mesh.indices.push_back(v11);
            mesh.indices.push_back(v10);
        }
    }

    // The stitch skirt follows the same 64-quad page perimeter. A coarse edge can
    // interpolate between samples a whole cell apart, so its difference from the fine
    // edge can approach the full node height range; the skirt must cover that range,
    // not a fraction of it, or steep mixed-LOD edges crack.
    const f32 height_range = mesh.bounds.max.y - mesh.bounds.min.y;
    const f32 skirt_depth = std::max(2.0f, height_range);
    std::vector<u32> edge;
    edge.reserve(static_cast<usize>(side) * 4);
    for (u32 i = 0; i < side; ++i) {
        edge.push_back(i);
    }
    for (u32 j = 1; j < side; ++j) {
        edge.push_back(j * side + (side - 1u));
    }
    for (u32 i = side - 1u; i-- > 0;) {
        edge.push_back((side - 1u) * side + i);
    }
    for (u32 j = side - 1u; j-- > 1u;) {
        edge.push_back(j * side);
    }
    const u32 skirt_base = static_cast<u32>(mesh.vertices.size());
    for (const u32 index : edge) {
        TerrainVertex skirt = mesh.vertices[index];
        skirt.position.y -= skirt_depth;
        mesh.bounds.expand(skirt.position);
        mesh.vertices.push_back(skirt);
    }
    for (u32 index = 0; index < static_cast<u32>(edge.size()); ++index) {
        const u32 next = (index + 1u) % static_cast<u32>(edge.size());
        const u32 a = edge[index];
        const u32 b = edge[next];
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(skirt_base + next);
        mesh.indices.push_back(a);
        mesh.indices.push_back(skirt_base + next);
        mesh.indices.push_back(skirt_base + index);
    }
    return mesh;
}

LandscapePageStats Landscape::page_stats() const {
    LandscapePageStats stats;
    stats.stored_pages = static_cast<u32>(heightfield_.stored_page_count());
    stats.resident_pages = static_cast<u32>(heightfield_.resident_count());
    stats.page_requests = frame_page_requests_;
    stats.page_fallbacks = frame_page_fallbacks_;
    stats.page_bytes = heightfield_.resident_bytes();
    stats.evictions = heightfield_.eviction_count();
    if (streamer_ != nullptr) {
        const terrain::PageStreamStats stream = streamer_->stats();
        stats.async_enabled = true;
        stats.async_requests = stream.requests_issued;
        stats.async_commits = stream.commits;
        stats.async_cancelled = stream.cancelled;
        stats.async_failures = stream.failures;
        stats.async_pending = stream.queued + stream.in_flight + stream.ready;
        stats.async_last_commit_ms = stream.last_commit_ms;
        stats.async_total_commit_ms = stream.total_commit_ms;
        stats.async_max_decode_ms = stream.max_decode_ms;
    }
    return stats;
}

bool Landscape::set_page_provider(std::shared_ptr<terrain::PageProvider> provider, bool authoritative,
                                  const terrain::PageStreamConfig& config) {
    streamer_.reset();
    if (!valid() || provider == nullptr) {
        return false;
    }
    if (!heightfield_.attach_page_provider(std::move(provider), authoritative)) {
        return false;
    }
    stream_config_ = config;
    streamer_ = std::make_unique<terrain::AsyncPageStreamer>(heightfield_, heightfield_.page_provider(),
                                                             stream_config_);
    if (!streamer_->valid()) {
        streamer_.reset();
        return false;
    }
    return true;
}

void Landscape::clear_page_provider() {
    streamer_.reset();
    heightfield_.detach_page_provider();
}

u32 Landscape::pump_page_stream(u32 budget) {
    if (streamer_ == nullptr) {
        return 0;
    }
    return streamer_->commit(budget);
}

bool Landscape::stream_pending() const {
    return streamer_ != nullptr && !streamer_->idle();
}

void Landscape::refine_node(const Frustum& frustum, const Vec3& camera_position,
                            const LandscapeLodSettings& settings, u32 level, u32 page_x, u32 page_z,
                            LandscapeLodResult& result) const {
    if (!valid() || settings.max_nodes == 0u) {
        return;
    }
    const terrain::PageKey key{level, static_cast<i32>(page_x), static_cast<i32>(page_z)};
    const std::optional<terrain::PageInfo> info = heightfield_.lod_page_info(key);
    if (!info.has_value()) {
        return;
    }
    const u32 page_cells = heightfield_.page_quads() << level;
    const f32 size = static_cast<f32>(page_cells) * heightfield_.spacing();
    const f32 min_x = std::max(desc_.origin.x, info->origin_x);
    const f32 min_z = std::max(desc_.origin.z, info->origin_z);
    const f32 max_x = std::min(desc_.origin.x + heightfield_.extent_x(), info->origin_x + size);
    const f32 max_z = std::min(desc_.origin.z + heightfield_.extent_z(), info->origin_z + size);
    const f32 cull_margin = std::max(kSkirtDepth, (info->max_height - info->min_height) * 0.10f);
    AABB bounds;
    bounds.min = Vec3{min_x, desc_.origin.y + info->min_height - cull_margin, min_z};
    bounds.max = Vec3{max_x, desc_.origin.y + info->max_height, max_z};
    if (!bounds.is_valid() || !frustum.intersects(bounds)) {
        return;
    }

    const Vec3 closest{clamp(camera_position.x, bounds.min.x, bounds.max.x),
                       clamp(camera_position.y, bounds.min.y, bounds.max.y),
                       clamp(camera_position.z, bounds.min.z, bounds.max.z)};
    const f32 distance = length(closest - camera_position);
    const f32 sample_spacing = heightfield_.spacing() * static_cast<f32>(1u << level);
    const f32 height_range = info->max_height - info->min_height;
    const f32 geometric_error = std::max(sample_spacing * 0.5f, height_range * 0.02f);
    const f32 tan_half_fov = std::tan(std::max(settings.vertical_fov_radians, 0.01f) * 0.5f);
    const f32 screen_error = geometric_error * static_cast<f32>(settings.viewport_height) /
                             (2.0f * tan_half_fov * std::max(distance, 1.0f));

    // Child pages always exist in the hierarchy once `level > 0`; a provider that lacks one
    // simply falls back to this page's ancestor at sampling time. Keeping existence structural
    // avoids a synchronous provider read per child per frame.
    const bool children_exist = level > 0;

    const bool refine =
        children_exist && level > settings.min_level && screen_error > settings.max_screen_error_px;
    if (refine) {
        // Build the children in a local result so an over-budget subtree can be discarded and
        // this coarser node emitted instead. Appending children directly let a deep first child
        // consume the remaining budget and silently drop the later quadrants (terrain holes).
        LandscapeLodResult children;
        // Share the parent's request count so the per-frame page-request budget is global, not
        // per-quadrant. Four independent child budgets would issue up to 4x the cap.
        children.page_requests = result.page_requests;
        for (u32 dz = 0; dz < 2; ++dz) {
            for (u32 dx = 0; dx < 2; ++dx) {
                refine_node(frustum, camera_position, settings, level - 1u, page_x * 2u + dx,
                            page_z * 2u + dz, children);
            }
        }
        // Requests have already been issued by the recursive calls; account for them even when
        // the subtree is discarded, but only count fallbacks for nodes that survive.
        result.page_requests = children.page_requests;
        if (result.nodes.size() + children.nodes.size() <= settings.max_nodes) {
            result.page_fallbacks += children.page_fallbacks;
            result.nodes.insert(result.nodes.end(), std::make_move_iterator(children.nodes.begin()),
                                std::make_move_iterator(children.nodes.end()));
            return;
        }
    }

    LandscapeNode node;
    node.level = level;
    node.page_x = page_x;
    node.page_z = page_z;
    node.distance = distance;
    node.screen_error_px = screen_error;
    node.bounds = bounds;
    if (!heightfield_.is_resident(key) && result.page_requests < settings.max_page_requests) {
        if (streamer_ != nullptr) {
            if (streamer_->request(key)) {
                ++result.page_requests;
            }
        } else if (heightfield_.ensure_resident(key)) {
            ++result.page_requests;
        }
    }
    node.page_resident = heightfield_.is_resident(key);
    if (!node.page_resident) {
        ++result.page_fallbacks;
    }
    result.nodes.push_back(node);
}

LandscapeLodResult Landscape::select_lod_nodes(const Frustum& frustum, const Vec3& camera_position,
                                               const LandscapeLodSettings& settings) const {
    LandscapeLodResult result;
    frame_page_requests_ = 0;
    frame_page_fallbacks_ = 0;
    if (!valid() || settings.max_nodes == 0) {
        return result;
    }
    if (streamer_ != nullptr && settings.max_page_commits != 0) {
        (void)streamer_->commit(settings.max_page_commits);
    }
    const u32 root_level = heightfield_.root_level();
    refine_node(frustum, camera_position, settings, root_level, 0, 0, result);
    frame_page_requests_ = result.page_requests;
    frame_page_fallbacks_ = result.page_fallbacks;
    if (streamer_ != nullptr) {
        // Anything queued for last frame's nodes but absent from this frame's selection is no
        // longer interest and is cancelled before its page can consume a commit slot.
        std::vector<terrain::PageKey> active;
        active.reserve(result.nodes.size());
        for (const LandscapeNode& node : result.nodes) {
            active.push_back(node.page_key());
        }
        (void)streamer_->cancel_outside(active);
    }
    return result;
}

u32 Landscape::select_lod(u32 chunk_x, u32 chunk_z, const Vec3& camera_position,
                          std::span<const f32> lod_distances) const {
    const AABB bounds = chunk_bounds(chunk_x, chunk_z);
    if (!bounds.is_valid()) {
        return 1;
    }
    return select_lod_for_bounds(bounds, camera_position, lod_distances);
}

u32 Landscape::select_lod_for_bounds(const AABB& bounds, const Vec3& camera_position,
                                     std::span<const f32> lod_distances) const {
    const f32 distance = length(bounds.center() - camera_position);
    const f32 first = lod_distances.size() > 0 ? lod_distances[0] : 96.0f;
    const f32 second = lod_distances.size() > 1 ? lod_distances[1] : 256.0f;
    const f32 third = lod_distances.size() > 2 ? lod_distances[2] : 640.0f;
    u32 step = 1;
    if (distance >= third) {
        step = 8;
    } else if (distance >= second) {
        step = 4;
    } else if (distance >= first) {
        step = 2;
    }
    return clamp_lod_step(desc_.quads_per_chunk, step);
}

void Landscape::cull_chunks(const Frustum& frustum, const Vec3& camera_position,
                            std::vector<ChunkDraw>& draws, std::span<const f32> lod_distances) const {
    draws.clear();
    if (!valid()) {
        return;
    }
    draws.reserve(chunk_count());
    for (u32 chunk_z = 0; chunk_z < desc_.chunks_z; ++chunk_z) {
        for (u32 chunk_x = 0; chunk_x < desc_.chunks_x; ++chunk_x) {
            const AABB bounds = chunk_bounds(chunk_x, chunk_z);
            if (!frustum.intersects(bounds)) {
                continue;
            }
            ChunkDraw draw;
            draw.chunk_x = chunk_x;
            draw.chunk_z = chunk_z;
            draw.lod_step = select_lod_for_bounds(bounds, camera_position, lod_distances);
            draw.distance = length(bounds.center() - camera_position);
            draws.push_back(draw);
        }
    }
}

LandscapeMaterialUniforms make_landscape_material(const LandscapeDesc& desc) {
    LandscapeMaterialUniforms uniforms;
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        const LandscapeLayer& source = desc.layers[layer];
        uniforms.layer_color[layer] = source.color;
        uniforms.layer_params[layer] =
            Vec4{source.uv_scale.x, source.metallic, source.specular, source.height_bias};
    }
    uniforms.splat_params.x = static_cast<f32>(kLandscapeLayerCount);
    uniforms.terrain_params =
        Vec4{desc.chunk_size, desc.height_scale, 2.0f, static_cast<f32>(desc.quads_per_chunk)};
    return uniforms;
}

LandscapeEditSession::LandscapeEditSession(Landscape& landscape, u32 max_undo)
    : landscape_(landscape), max_undo_(std::max(1u, max_undo)) {
    undo_.reserve(max_undo_);
}

void LandscapeEditSession::begin_stroke() {
    if (!landscape_.valid() || stroke_open_) {
        return;
    }
    Snapshot snapshot;
    snapshot.heights = landscape_.heightfield().serialize();
    const SplatMap& splat = landscape_.splat();
    snapshot.weights.width = splat.width();
    snapshot.weights.height = splat.height();
    snapshot.weights.weights.assign(splat.data().begin(), splat.data().end());
    if (undo_.size() >= max_undo_) {
        undo_.erase(undo_.begin());
    }
    undo_.push_back(std::move(snapshot));
    stroke_open_ = true;
    stroke_dirty_ = false;
}

bool LandscapeEditSession::sculpt(f32 world_x, f32 world_z, f32 radius, f32 strength, f32 delta_height) {
    if (!stroke_open_ || !landscape_.valid() || radius <= kEpsilon) {
        return false;
    }
    Heightfield& heightfield = landscape_.heightfield();
    const LandscapeDesc& desc = landscape_.desc();
    const f32 grid_x = (world_x - desc.origin.x) / heightfield.spacing();
    const f32 grid_z = (world_z - desc.origin.z) / heightfield.spacing();
    const f32 grid_radius = radius / heightfield.spacing();
    const i32 min_x = std::max(0, static_cast<i32>(std::floor(grid_x - grid_radius)));
    const i32 max_x = std::min(static_cast<i32>(heightfield.width()) - 1,
                               static_cast<i32>(std::ceil(grid_x + grid_radius)));
    const i32 min_z = std::max(0, static_cast<i32>(std::floor(grid_z - grid_radius)));
    const i32 max_z = std::min(static_cast<i32>(heightfield.height()) - 1,
                               static_cast<i32>(std::ceil(grid_z + grid_radius)));
    const f32 limit = std::max(desc.height_scale * 4.0f, 1.0f);
    bool changed = false;
    heightfield.begin_batch_edit();
    for (i32 z = min_z; z <= max_z; ++z) {
        for (i32 x = min_x; x <= max_x; ++x) {
            const f32 dx = static_cast<f32>(x) - grid_x;
            const f32 dz = static_cast<f32>(z) - grid_z;
            const f32 falloff = brush_falloff(std::sqrt(dx * dx + dz * dz), grid_radius);
            if (falloff <= 0.0f) {
                continue;
            }
            const f32 old_height = heightfield.at_sample(static_cast<u32>(x), static_cast<u32>(z));
            const f32 new_height = clamp(old_height + delta_height * strength * falloff, -limit, limit);
            heightfield.set_sample(static_cast<u32>(x), static_cast<u32>(z), new_height);
            changed = changed || std::fabs(new_height - old_height) > 1.0e-6f;
        }
    }
    // One begin above, so the matching end is the outermost: it rebuilds the hierarchy
    // once, after the whole stroke. A refused end (no matching begin) would leave the
    // brush's writes deferred, and the case below keeps the brush's own read-back
    // correct in that window by checking `changed` from the samples it wrote.
    (void)heightfield.end_batch_edit();
    if (changed) {
        heightfield.refresh_extents();
        stroke_dirty_ = true;
    }
    return changed;
}

bool LandscapeEditSession::paint(f32 world_x, f32 world_z, f32 radius, f32 strength, u32 layer) {
    if (!stroke_open_ || !landscape_.valid()) {
        return false;
    }
    const LandscapeDesc& desc = landscape_.desc();
    const Heightfield& heightfield = landscape_.heightfield();
    const f32 grid_x = (world_x - desc.origin.x) / heightfield.spacing();
    const f32 grid_z = (world_z - desc.origin.z) / heightfield.spacing();
    const f32 grid_radius = radius / heightfield.spacing();
    const bool changed = landscape_.splat().paint_weight(grid_x, grid_z, grid_radius, strength, layer);
    stroke_dirty_ = stroke_dirty_ || changed;
    return changed;
}

void LandscapeEditSession::end_stroke() {
    if (!stroke_open_) {
        return;
    }
    stroke_open_ = false;
    if (stroke_dirty_) {
        ++strokes_;
    } else {
        undo_.pop_back();
    }
    stroke_dirty_ = false;
}

bool LandscapeEditSession::undo() {
    if (undo_.empty() || !landscape_.valid()) {
        return false;
    }
    Snapshot snapshot = std::move(undo_.back());
    undo_.pop_back();
    if (!snapshot.heights.empty() &&
        !landscape_.heightfield().deserialize(snapshot.heights)) {
        // Keep the entry so a failed restore does not silently consume history.
        undo_.push_back(std::move(snapshot));
        return false;
    }
    if (snapshot.weights.width == landscape_.splat().width() &&
        snapshot.weights.height == landscape_.splat().height()) {
        std::copy(snapshot.weights.weights.begin(), snapshot.weights.weights.end(),
                  landscape_.splat().data().begin());
    }
    return true;
}

bool validate_landscape_budget(const LandscapeFrameStats& stats, const LandscapeBudget& budget,
                               std::string* reason) {
    const auto fail = [reason](const char* message) {
        if (reason != nullptr) {
            *reason = message;
        }
        return false;
    };
    // `chunks_total` is the authored landscape size, not a per-frame cost; only the visible
    // count is budgeted. Checking the total rejected a valid large landscape even when culling
    // selected a small set.
    if (stats.chunks_visible > budget.max_visible_chunks) {
        return fail("visible chunk count exceeds budget");
    }
    if (stats.draw_calls > budget.max_draw_calls) {
        return fail("landscape/foliage draw calls exceed budget");
    }
    if (stats.terrain_triangles > budget.max_terrain_triangles) {
        return fail("terrain triangle count exceeds budget");
    }
    if (stats.foliage_instances > budget.max_foliage_instances) {
        return fail("foliage instance count exceeds budget");
    }
    if (stats.foliage_visible > stats.foliage_instances) {
        return fail("visible foliage exceeds total instances");
    }
    if (stats.cull_ms > budget.max_cull_ms) {
        return fail("CPU cull time exceeds budget");
    }
    if (budget.max_page_requests != 0 && stats.page_requests > budget.max_page_requests) {
        return fail("terrain page requests exceed budget");
    }
    if (budget.max_resident_page_bytes != 0 && stats.page_bytes > budget.max_resident_page_bytes) {
        return fail("resident terrain page bytes exceed budget");
    }
    if (budget.max_resident_pages != 0 && stats.resident_pages > budget.max_resident_pages) {
        return fail("resident terrain page count exceeds budget");
    }
    if (reason != nullptr) {
        reason->clear();
    }
    return true;
}

} // namespace whale::renderer
