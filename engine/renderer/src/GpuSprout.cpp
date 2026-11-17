#include "whale/renderer/GpuSprout.h"

#include "readback/ReadbackCount.h"
#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace whale::renderer {
namespace {

constexpr f32 kTwoPi = 6.283185307179586f;

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

// 64-bit helpers on two 32-bit words. These are the host mirror of the shader's
// `mul_high/shr64/shl64/mul64/mix64/combine_seed` family.
u32 mul_high(u32 a, u32 b) {
    const u32 a0 = a & 0xFFFFu;
    const u32 a1 = a >> 16u;
    const u32 b0 = b & 0xFFFFu;
    const u32 b1 = b >> 16u;
    const u32 p0 = a0 * b0;
    const u32 p1 = a0 * b1;
    const u32 p2 = a1 * b0;
    const u32 p3 = a1 * b1;
    const u32 middle = (p0 >> 16u) + (p1 & 0xFFFFu) + (p2 & 0xFFFFu);
    return p3 + (p1 >> 16u) + (p2 >> 16u) + (middle >> 16u);
}

SproutScatterSeed xor64(SproutScatterSeed a, SproutScatterSeed b) {
    return {a.lo ^ b.lo, a.hi ^ b.hi};
}

SproutScatterSeed shr64(SproutScatterSeed value, u32 bits) {
    return {(value.lo >> bits) | (value.hi << (32u - bits)), value.hi >> bits};
}

SproutScatterSeed shl64(SproutScatterSeed value, u32 bits) {
    return {value.lo << bits, (value.hi << bits) | (value.lo >> (32u - bits))};
}

SproutScatterSeed mul64(SproutScatterSeed value, SproutScatterSeed constant) {
    const u32 low = value.lo * constant.lo;
    const u32 high =
        mul_high(value.lo, constant.lo) + value.lo * constant.hi + value.hi * constant.lo;
    return {low, high};
}

constexpr SproutScatterSeed kMixA{0xC7D90821u, 0xB6E1F3A5u};
constexpr SproutScatterSeed kMixB{0xF0A2B486u, 0x91C3D5E7u};
constexpr SproutScatterSeed kMixC{0xC9D20486u, 0xE7F1A3B5u};

f32 wrap_f32(f32 value, f32 low, f32 high) {
    // Written as ordered comparisons, so a NaN - which fails both of them - passed straight
    // through: the bilinear weights below then narrowed it with static_cast<i32> (undefined) and
    // the height field answered NaN for a NaN sample. A non-finite value now clamps to `low`.
    if (!(value >= low)) {
        return low;
    }
    return value > high ? high : value;
}

Quat align_up_to(const Vec3& normal) {
    const Vec3 up = Vec3::unit_y();
    const f32 cosine = std::clamp(dot(up, normal), -1.0f, 1.0f);
    if (cosine > 0.99999f) {
        return Quat::identity();
    }
    if (cosine < -0.99999f) {
        return Quat::from_axis_angle(Vec3::unit_z(), kPi);
    }
    const Vec3 axis = normalize(cross(up, normal));
    return Quat::from_axis_angle(axis, std::acos(cosine));
}

// Bilinear sample. `sample_density_field` shares the texel math with the shader.
f32 bilinear(std::span<const f32> values, u32 width, u32 height, const AABB& bounds, f32 x,
             f32 z) {
    const f32 span_x = bounds.max.x - bounds.min.x;
    const f32 span_z = bounds.max.z - bounds.min.z;
    if (!(span_x > 0.0f) || !(span_z > 0.0f)) {
        return 0.0f;
    }
    const f32 u = wrap_f32((x - bounds.min.x) / span_x, 0.0f, 1.0f) * static_cast<f32>(width - 1);
    const f32 v = wrap_f32((z - bounds.min.z) / span_z, 0.0f, 1.0f) * static_cast<f32>(height - 1);
    i32 x0 = static_cast<i32>(std::floor(u));
    i32 z0 = static_cast<i32>(std::floor(v));
    x0 = std::clamp(x0, 0, static_cast<i32>(width) - 1);
    z0 = std::clamp(z0, 0, static_cast<i32>(height) - 1);
    const i32 x1 = std::min(x0 + 1, static_cast<i32>(width) - 1);
    const i32 z1 = std::min(z0 + 1, static_cast<i32>(height) - 1);
    const f32 fx = u - static_cast<f32>(x0);
    const f32 fz = v - static_cast<f32>(z0);
    const auto at = [&](i32 cx, i32 cz) {
        return values[static_cast<usize>(cz) * width + static_cast<usize>(cx)];
    };
    const f32 h00 = at(x0, z0);
    const f32 h10 = at(x1, z0);
    const f32 h01 = at(x0, z1);
    const f32 h11 = at(x1, z1);
    return lerp(lerp(h00, h10, fx), lerp(h01, h11, fx), fz);
}

bool scatter_slot(const GpuSproutScatterParams& params, const GpuSproutHeightField& field,
                  const GpuSproutGrid& grid, u32 slot, GpuSproutPoint& point) {
    const u32 columns = grid.columns;
    const i32 gx = grid.ix0 + static_cast<i32>(slot % columns);
    const i32 gz = grid.iz0 + static_cast<i32>(slot / columns);
    const f32 spacing = std::max(0.01f, params.spacing);
    const f32 jitter = std::clamp(params.jitter, 0.0f, 1.0f);

    SproutScatterRng rng(sprout_scatter_stream_seed(params.seed, params.node_id, 1, gx, gz,
                                                    0x53555246ull));
    const f32 unit_x = rng.next_f32();
    const f32 unit_z = rng.next_f32();
    const f32 x =
        params.bounds.min.x + (static_cast<f32>(gx) + 0.5f + (unit_x - 0.5f) * jitter) * spacing;
    const f32 z =
        params.bounds.min.z + (static_cast<f32>(gz) + 0.5f + (unit_z - 0.5f) * jitter) * spacing;
    if (x < params.bounds.min.x || x > params.bounds.max.x || z < params.bounds.min.z ||
        z > params.bounds.max.z) {
        return false;
    }
    if (x < field.bounds.min.x || x > field.bounds.max.x || z < field.bounds.min.z ||
        z > field.bounds.max.z) {
        return false;
    }

    const f32 height = gpu_sprout_field_height(field, x, z);
    const Vec3 normal = gpu_sprout_field_normal(field, x, z);

    f32 density = std::clamp(params.density, 0.0f, 1.0f);
    if (field.density.size() >= static_cast<usize>(field.width) * field.height) {
        density *= bilinear(field.density, field.width, field.height, field.bounds, x, z);
    }
    density = std::clamp(density, 0.0f, 1.0f);
    if (density < 1.0f && rng.next_f32() >= density) {
        return false;
    }

    const u32 seed = rng.next_u32();
    point.position = Vec4{x, height, z, 1.0f};
    if (params.align_to_normal) {
        const Quat rotation = align_up_to(normal);
        point.rotation = Vec4{rotation.x, rotation.y, rotation.z, rotation.w};
    } else {
        point.rotation = Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    }
    point.scale = Vec4{1.0f, 1.0f, 1.0f, 0.0f};
    point.meta = {slot, seed, 0u, 0u};
    return true;
}

} // namespace

// --- public reference helpers --------------------------------------------

bool GpuSproutHeightField::valid() const {
    if (width < 2 || height < 2 || !bounds.is_valid()) {
        return false;
    }
    const usize count = static_cast<usize>(width) * height;
    if (heights.size() < count) {
        return false;
    }
    return density.empty() || density.size() >= count;
}

f32 gpu_sprout_field_height(const GpuSproutHeightField& field, f32 x, f32 z) {
    if (!field.valid()) {
        return 0.0f;
    }
    return bilinear(field.heights, field.width, field.height, field.bounds, x, z);
}

Vec3 gpu_sprout_field_normal(const GpuSproutHeightField& field, f32 x, f32 z) {
    constexpr f32 kStep = 0.5f;
    const f32 left = gpu_sprout_field_height(field, x - kStep, z);
    const f32 right = gpu_sprout_field_height(field, x + kStep, z);
    const f32 down = gpu_sprout_field_height(field, x, z - kStep);
    const f32 up = gpu_sprout_field_height(field, x, z + kStep);
    return normalize(Vec3{-(right - left) / (2.0f * kStep), 1.0f, -(up - down) / (2.0f * kStep)});
}

SproutScatterSeed sprout_scatter_mix64(SproutScatterSeed value) {
    value = xor64(value, shr64(value, 30));
    value = mul64(value, kMixA);
    value = xor64(value, shr64(value, 27));
    value = mul64(value, kMixB);
    value = xor64(value, shr64(value, 31));
    return value;
}

SproutScatterSeed sprout_scatter_combine_seed(SproutScatterSeed base, SproutScatterSeed a,
                                              SproutScatterSeed b, SproutScatterSeed c) {
    SproutScatterSeed state = sprout_scatter_mix64(xor64(base, kMixC));
    state = sprout_scatter_mix64(xor64(state, mul64(a, kMixA)));
    state = sprout_scatter_mix64(xor64(state, mul64(b, kMixB)));
    state = sprout_scatter_mix64(xor64(state, mul64(c, kMixC)));
    if (state.lo == 0u && state.hi == 0u) {
        return kMixA;
    }
    return state;
}

SproutScatterSeed sprout_scatter_stream_seed(u64 base, u32 node, u32 stream, i32 cell_x,
                                             i32 cell_z, u64 element) {
    const SproutScatterSeed base_pair{static_cast<u32>(base), static_cast<u32>(base >> 32u)};
    const SproutScatterSeed a_pair{stream, node};
    const SproutScatterSeed cell_pair{static_cast<u32>(cell_z), static_cast<u32>(cell_x)};
    const SproutScatterSeed element_pair{static_cast<u32>(element), static_cast<u32>(element >> 32u)};
    return sprout_scatter_combine_seed(base_pair, a_pair, cell_pair, element_pair);
}

SproutScatterRng::SproutScatterRng(SproutScatterSeed seed) : state_(seed) {
    if (state_.lo == 0u && state_.hi == 0u) {
        state_ = kMixA;
    }
}

u32 SproutScatterRng::next_u32() {
    state_ = xor64(state_, shr64(state_, 12));
    state_ = xor64(state_, shl64(state_, 25));
    state_ = xor64(state_, shr64(state_, 27));
    return mul64(state_, kMixC).hi;
}

f32 SproutScatterRng::next_f32() {
    return static_cast<f32>(next_u32() >> 8u) * (1.0f / 16777216.0f);
}

bool gpu_sprout_grid(const GpuSproutScatterParams& params, GpuSproutGrid& grid) {
    if (!params.bounds.is_valid() || !(params.spacing > 0.0f)) {
        return false;
    }
    const f32 spacing = std::max(0.01f, params.spacing);
    const f32 min_x = params.bounds.min.x;
    const f32 max_x = params.bounds.max.x;
    const f32 min_z = params.bounds.min.z;
    const f32 max_z = params.bounds.max.z;
    // Same padded range as the Sprout grid_range() with limit == domain: the
    // lattice is anchored at bounds.min and one ring of candidates bleeds past
    // each edge so jitter can be rejected against the domain.
    const i32 ix0 = -1;
    const i32 ix1 = static_cast<i32>(std::ceil((max_x - min_x) / spacing)) + 1;
    const i32 iz0 = -1;
    const i32 iz1 = static_cast<i32>(std::ceil((max_z - min_z) / spacing)) + 1;
    if (ix1 < ix0 || iz1 < iz0) {
        return false;
    }
    const u64 columns = static_cast<u64>(ix1 - ix0 + 1);
    const u64 rows = static_cast<u64>(iz1 - iz0 + 1);
    if (columns == 0u || rows == 0u || columns * rows > kGpuSproutMaxSlots) {
        return false;
    }
    grid.ix0 = ix0;
    grid.iz0 = iz0;
    grid.columns = static_cast<u32>(columns);
    grid.rows = static_cast<u32>(rows);
    return true;
}

bool evaluate_sprout_scatter_cpu(const GpuSproutScatterParams& params,
                                 const GpuSproutHeightField& field,
                                 std::vector<GpuSproutPoint>& out, u32* accepted_total,
                                 std::string* error) {
    out.clear();
    if (!field.valid()) {
        set_error(error, "sprout scatter: the height field is invalid");
        return false;
    }
    GpuSproutGrid grid;
    if (!gpu_sprout_grid(params, grid)) {
        set_error(error, "sprout scatter: the placement grid is invalid or too large");
        return false;
    }
    const u32 cap = params.max_instances;
    const u32 slots = grid.slot_count();
    out.reserve(std::min<usize>(slots, cap));
    u32 accepted = 0;
    for (u32 slot = 0; slot < slots; ++slot) {
        GpuSproutPoint point;
        if (!scatter_slot(params, field, grid, slot, point)) {
            continue;
        }
        ++accepted;
        if (out.size() < cap) {
            out.push_back(point);
        }
    }
    if (accepted_total != nullptr) {
        *accepted_total = accepted;
    }
    return true;
}

GpuSproutInstance sprout_make_instance(const GpuSproutPoint& point,
                                       const GpuSproutScatterParams& params) {
    GpuSproutInstance instance;
    instance.position = point.position.xyz();
    instance.rotation = Quat{point.rotation.x, point.rotation.y, point.rotation.z, point.rotation.w};
    instance.scale = point.scale.xyz();
    instance.density = point.position.w;
    instance.seed = point.meta[1];
    instance.stable_index = point.meta[0];
    const u32 variants = std::max(1u, params.variant_count);
    instance.mesh = params.mesh + (params.foliage ? (instance.seed % variants) : 0u);
    instance.material = params.material;
    if (params.foliage) {
        const f32 height = std::fabs(instance.position.y);
        const f32 shade = 0.72f + 0.28f * (1.0f - std::clamp(height / 40.0f, 0.0f, 1.0f));
        instance.color =
            Vec4{params.color.x * shade, params.color.y * shade, params.color.z * shade, 1.0f};
        instance.params = Vec4{params.max_distance * 0.72f, params.max_distance, params.wind, 0.0f};
    } else {
        instance.color = params.color;
        instance.params = Vec4{params.max_distance * 0.8f, params.max_distance, 0.0f, 0.0f};
    }
    return instance;
}

GpuSproutDraw sprout_make_draw(const GpuSproutInstance& instance) {
    GpuSproutDraw draw;
    draw.position_scale = Vec4{instance.position, (std::fabs(instance.scale.x) +
                                                  std::fabs(instance.scale.y) +
                                                  std::fabs(instance.scale.z)) /
                                                     3.0f};
    const Vec3 forward = instance.rotation.rotate(Vec3{0.0f, 0.0f, 1.0f});
    const f32 yaw = std::atan2(forward.x, forward.z);
    const f32 phase = static_cast<f32>(instance.seed & 0xFFFFu) / 65535.0f * kTwoPi;
    draw.rotation_params = Vec4{yaw, phase, static_cast<f32>(instance.mesh),
                                static_cast<f32>(instance.seed)};
    draw.tint = instance.color;
    draw.params = instance.params;
    return draw;
}

// --- facade ---------------------------------------------------------------

struct GpuSproutScatter::Impl {
    std::unique_ptr<rhi::Buffer> heights;
    std::unique_ptr<rhi::Buffer> density;
    std::unique_ptr<rhi::Buffer> slot_flags;
    std::unique_ptr<rhi::Buffer> group_counts;
    std::unique_ptr<rhi::Buffer> group_offsets;
    std::unique_ptr<rhi::Buffer> points;
    std::unique_ptr<rhi::Buffer> counts;
    std::unique_ptr<rhi::Buffer> staging;
    std::unique_ptr<rhi::Buffer> draws;
    std::unique_ptr<rhi::DescriptorSetLayout> layout;
    std::unique_ptr<rhi::DescriptorSet> set;
    std::unique_ptr<rhi::Pipeline> pipeline;
};

GpuSproutScatter::GpuSproutScatter() = default;

GpuSproutScatter::~GpuSproutScatter() {
    destroy();
}

void GpuSproutScatter::destroy_gpu() {
    if (gpu_ != nullptr) {
        gpu_->set.reset();
        gpu_->layout.reset();
        gpu_->pipeline.reset();
        gpu_->heights.reset();
        gpu_->density.reset();
        gpu_->slot_flags.reset();
        gpu_->group_counts.reset();
        gpu_->group_offsets.reset();
        gpu_->points.reset();
        gpu_->counts.reset();
        gpu_->staging.reset();
        gpu_->draws.reset();
    }
    gpu_.reset();
    device_ = nullptr;
    cpu_fallback_ = true;
    used_gpu_ = false;
}

void GpuSproutScatter::destroy() {
    destroy_gpu();
    desc_ = GpuSproutScatterDesc{};
    heights_.clear();
    density_.clear();
    points_.clear();
    committed_.clear();
    valid_ = false;
    slot_count_ = 0;
    group_count_ = 0;
    instance_capacity_ = 0;
    accepted_count_ = 0;
    instance_count_ = 0;
    commit_cursor_ = 0;
    dispatch_count_ = 0;
    draw_capacity_ = 0;
    error_.clear();
}

bool GpuSproutScatter::build_buffers(std::string* error) {
    if (device_ == nullptr) {
        return false;
    }
    if (gpu_ == nullptr) {
        gpu_ = std::make_unique<Impl>();
    }
    GpuSproutGrid grid;
    if (!gpu_sprout_grid(desc_.params, grid)) {
        set_error(error, "sprout scatter: the placement grid is invalid or too large");
        return false;
    }
    grid_ = grid;
    slot_count_ = grid.slot_count();
    group_count_ = (slot_count_ + kGpuSproutWorkgroup - 1u) / kGpuSproutWorkgroup;
    instance_capacity_ = std::min(slot_count_, desc_.params.max_instances);
    draw_capacity_ = std::max(1u, instance_capacity_);

    const f32 default_density = 1.0f;
    const void* density_data = density_.empty() ? static_cast<const void*>(&default_density)
                                                : static_cast<const void*>(density_.data());
    const u64 density_count = density_.empty() ? 1u : static_cast<u64>(density_.size());

    gpu_->heights = device_->create_buffer(heights_.data(), heights_.size() * sizeof(f32),
                                           rhi::BufferUsage::Storage);
    gpu_->density = device_->create_buffer(density_data, density_count * sizeof(f32),
                                           rhi::BufferUsage::Storage);
    gpu_->slot_flags = device_->create_buffer(nullptr, std::max<u64>(1u, slot_count_) * sizeof(u32),
                                              rhi::BufferUsage::Storage);
    gpu_->group_counts =
        device_->create_buffer(nullptr, std::max<u64>(1u, group_count_) * sizeof(u32),
                               rhi::BufferUsage::Storage);
    gpu_->group_offsets =
        device_->create_buffer(nullptr, std::max<u64>(1u, group_count_ + 1u) * sizeof(u32),
                               rhi::BufferUsage::Storage);
    gpu_->points = device_->create_buffer(
        nullptr, std::max<u64>(1u, instance_capacity_) * sizeof(GpuSproutPoint),
        rhi::BufferUsage::Storage);
    gpu_->counts = device_->create_buffer(nullptr, 4u * sizeof(u32), rhi::BufferUsage::StorageDynamic);
    gpu_->staging = device_->create_buffer(
        nullptr, std::max<u64>(1u, instance_capacity_) * sizeof(GpuSproutPoint),
        rhi::BufferUsage::Staging);
    gpu_->draws = device_->create_buffer(nullptr, std::max<u64>(1u, draw_capacity_) * sizeof(GpuSproutDraw),
                                         rhi::BufferUsage::StorageDynamic);
    if (!gpu_->heights || !gpu_->density || !gpu_->slot_flags || !gpu_->group_counts ||
        !gpu_->group_offsets || !gpu_->points || !gpu_->counts || !gpu_->staging || !gpu_->draws) {
        set_error(error, "sprout scatter: failed to create the scatter buffers");
        return false;
    }

    gpu_->set.reset();
    gpu_->layout.reset();
    return true;
}

bool GpuSproutScatter::build_gpu(rhi::Device& device, std::string* error) {
    if (gpu_ == nullptr) {
        gpu_ = std::make_unique<Impl>();
    }
    const std::vector<u8> code(desc_.compute_spirv.begin(), desc_.compute_spirv.end());
    if (code.empty()) {
        set_error(error, "sprout scatter: missing sprout_scatter.comp.spv");
        return false;
    }

    const rhi::DescriptorBinding bindings[] = {
        {kGpuSproutBindingHeights, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kGpuSproutBindingDensity, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kGpuSproutBindingSlotFlags, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kGpuSproutBindingGroupCounts, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kGpuSproutBindingGroupOffsets, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kGpuSproutBindingPoints, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {kGpuSproutBindingCounts, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    gpu_->layout = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(bindings, std::size(bindings)));
    if (!gpu_->layout) {
        set_error(error, "sprout scatter: failed to create the descriptor layout");
        return false;
    }
    gpu_->set = device.create_descriptor_set(*gpu_->layout);
    if (!gpu_->set) {
        set_error(error, "sprout scatter: failed to allocate the descriptor set");
        return false;
    }
    gpu_->set->write_storage_buffer(kGpuSproutBindingHeights, *gpu_->heights);
    gpu_->set->write_storage_buffer(kGpuSproutBindingDensity, *gpu_->density);
    gpu_->set->write_storage_buffer(kGpuSproutBindingSlotFlags, *gpu_->slot_flags);
    gpu_->set->write_storage_buffer(kGpuSproutBindingGroupCounts, *gpu_->group_counts);
    gpu_->set->write_storage_buffer(kGpuSproutBindingGroupOffsets, *gpu_->group_offsets);
    gpu_->set->write_storage_buffer(kGpuSproutBindingPoints, *gpu_->points);
    gpu_->set->write_storage_buffer(kGpuSproutBindingCounts, *gpu_->counts);

    const rhi::DescriptorSetLayout* layouts[] = {gpu_->layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(GpuSproutPush);
    pipeline_desc.name = "sprout-scatter";
    gpu_->pipeline = device.create_compute_pipeline(pipeline_desc);
    if (!gpu_->pipeline) {
        set_error(error, "sprout scatter: failed to create the compute pipeline");
        return false;
    }
    return true;
}

bool GpuSproutScatter::create(rhi::Device* device, const GpuSproutScatterDesc& desc,
                              std::string* error) {
    destroy();
    desc_ = desc;
    desc_.height_field.heights = {};
    desc_.height_field.density = {};
    heights_.assign(desc.height_field.heights.begin(), desc.height_field.heights.end());
    density_.assign(desc.height_field.density.begin(), desc.height_field.density.end());
    desc_.height_field.heights = std::span<const f32>(heights_);
    desc_.height_field.density = std::span<const f32>(density_);

    if (!desc_.height_field.valid()) {
        set_error(error, "sprout scatter: the height field is invalid");
        return false;
    }
    if (desc_.params.max_instances == 0u) {
        set_error(error, "sprout scatter: max_instances must be non-zero");
        return false;
    }
    if (!gpu_sprout_grid(desc_.params, grid_)) {
        set_error(error, "sprout scatter: the placement grid is invalid or too large");
        return false;
    }
    valid_ = true;
    accepted_count_ = 0;
    instance_count_ = 0;

    if (device == nullptr || !device->capabilities().compute) {
        cpu_fallback_ = true;
        error_ = "compute is unavailable; using the CPU scatter path";
        set_error(error, error_);
        return true;
    }
    device_ = device;
    if (!build_buffers(error)) {
        error_ = error != nullptr ? *error : "sprout scatter buffer creation failed";
        destroy_gpu();
        return true;
    }
    if (!build_gpu(*device, error)) {
        error_ = (error != nullptr && !error->empty()) ? *error : "GPU sprout scatter creation failed";
        WHALE_LOG_WARN("sprout", "{}; falling back to the CPU scatter path", error_);
        destroy_gpu();
        return true;
    }
    cpu_fallback_ = false;
    return true;
}

bool GpuSproutScatter::configure(const GpuSproutScatterDesc& desc, std::string* error) {
    // Preserve the device across a rebuild; destroy_gpu() clears it because it is
    // also the teardown path.
    rhi::Device* device = device_;
    GpuSproutScatterDesc stored = desc;
    stored.height_field.heights = {};
    stored.height_field.density = {};
    heights_.assign(desc.height_field.heights.begin(), desc.height_field.heights.end());
    density_.assign(desc.height_field.density.begin(), desc.height_field.density.end());
    stored.height_field.heights = std::span<const f32>(heights_);
    stored.height_field.density = std::span<const f32>(density_);
    desc_ = stored;

    if (!desc_.height_field.valid() || desc_.params.max_instances == 0u) {
        set_error(error, "sprout scatter: invalid height field or instance cap");
        valid_ = false;
        return false;
    }
    if (!gpu_sprout_grid(desc_.params, grid_)) {
        set_error(error, "sprout scatter: the placement grid is invalid or too large");
        valid_ = false;
        return false;
    }
    valid_ = true;
    committed_.clear();
    points_.clear();
    instance_count_ = 0;
    accepted_count_ = 0;
    commit_cursor_ = 0;

    if (device == nullptr || gpu_ == nullptr) {
        cpu_fallback_ = true;
        device_ = nullptr;
        return true;
    }

    // Release the old buffers and descriptor set, then rebuild against the same
    // device. The pipeline is recreated as well so a failed rebuild leaves the
    // CPU path usable.
    gpu_->set.reset();
    gpu_->layout.reset();
    gpu_->pipeline.reset();
    gpu_->heights.reset();
    gpu_->density.reset();
    gpu_->slot_flags.reset();
    gpu_->group_counts.reset();
    gpu_->group_offsets.reset();
    gpu_->points.reset();
    gpu_->counts.reset();
    gpu_->staging.reset();
    gpu_->draws.reset();
    device_ = device;
    if (!build_buffers(error)) {
        error_ = error != nullptr ? *error : "sprout scatter buffer creation failed";
        destroy_gpu();
        return true;
    }
    if (!build_gpu(*device, error)) {
        error_ = (error != nullptr && !error->empty()) ? *error : "GPU sprout scatter creation failed";
        WHALE_LOG_WARN("sprout", "{}; falling back to the CPU scatter path", error_);
        destroy_gpu();
        return true;
    }
    cpu_fallback_ = false;
    used_gpu_ = false;
    return true;
}

void GpuSproutScatter::write_push(GpuSproutPush& push, u32 mode) const {
    push.seed_lo = static_cast<u32>(desc_.params.seed);
    push.seed_hi = static_cast<u32>(desc_.params.seed >> 32u);
    push.node_id = desc_.params.node_id;
    push.mode = mode;
    push.domain_min = Vec4{desc_.params.bounds.min, std::max(0.01f, desc_.params.spacing)};
    push.domain_max = Vec4{desc_.params.bounds.max, std::clamp(desc_.params.jitter, 0.0f, 1.0f)};
    push.field_min = Vec4{desc_.height_field.bounds.min.x, desc_.height_field.bounds.min.z,
                          0.0f, std::clamp(desc_.params.density, 0.0f, 1.0f)};
    push.field_width = desc_.height_field.width;
    push.field_height = desc_.height_field.height;
    push.density_map = density_.empty() ? 0u : 1u;
    push.flags = desc_.params.align_to_normal ? 1u : 0u;
    push.field_max = Vec4{desc_.height_field.bounds.max.x, desc_.height_field.bounds.max.z, 0.0f,
                          0.0f};
    push.ix0 = static_cast<u32>(grid_.ix0);
    push.iz0 = static_cast<u32>(grid_.iz0);
    push.columns = grid_.columns;
    push.rows = grid_.rows;
    push.slot_count = slot_count_;
    push.group_count = group_count_;
    push.max_instances = desc_.params.max_instances;
}

bool GpuSproutScatter::readback() {
    if (gpu_ == nullptr || !gpu_->counts || !gpu_->staging) {
        return false;
    }
    u32 counters[4] = {0u, 0u, 0u, 0u};
    if (!gpu_->counts->read(counters, sizeof(counters))) {
        return false;
    }
    accepted_count_ = counters[0];
    // The written count is data the shader wrote, not a size this reader controls
    // (readback/ReadbackCount.h). The scatter reserves its place slot with a CAS loop against
    // instance_capacity_, so a count above it means the prefix cap was exceeded and the points past it
    // were dropped; clamping would report the truncated list as the whole one, so refuse.
    u64 written = 0;
    if (readback::bound_readback_count(counters[1], instance_capacity_, written) ==
        readback::CountBound::Overflowed) {
        WHALE_LOG_WARN("sprout", "GPU scatter wrote {} instances above the {} capacity; the points "
                                 "past the capacity were dropped, so the readback is refused",
                       counters[1], instance_capacity_);
        points_.clear();
        instance_count_ = 0u;
        return false;
    }
    const u32 written_count = static_cast<u32>(written);
    points_.resize(written_count);
    if (written_count > 0u &&
        !gpu_->staging->read(points_.data(), static_cast<u64>(written_count) * sizeof(GpuSproutPoint))) {
        points_.clear();
        return false;
    }
    instance_count_ = written_count;
    return true;
}

bool GpuSproutScatter::run_gpu() {
    if (gpu_ == nullptr || !gpu_->pipeline || !gpu_->set || device_ == nullptr) {
        return false;
    }
    const u32 groups = (slot_count_ + kGpuSproutWorkgroup - 1u) / kGpuSproutWorkgroup;
    GpuSproutPush base;
    write_push(base, kGpuSproutModeCount);
    dispatch_count_ = 0;

    const bool recorded = device_->submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*gpu_->pipeline);
        commands.bind_compute_descriptor_set(0, *gpu_->set);
        const auto dispatch = [&](u32 mode) {
            GpuSproutPush push = base;
            push.mode = mode;
            commands.push_compute_constants(&push, sizeof(push));
            if (mode == kGpuSproutModePrefix) {
                commands.dispatch(1);
            } else if (groups > 0u) {
                commands.dispatch(groups);
            }
            commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
            ++dispatch_count_;
        };
        dispatch(kGpuSproutModeCount);
        dispatch(kGpuSproutModePrefix);
        if (instance_capacity_ > 0u) {
            dispatch(kGpuSproutModePlace);
            commands.buffer_barrier(*gpu_->points, rhi::BufferAccess::ShaderWrite,
                                    rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*gpu_->points, *gpu_->staging,
                                 static_cast<u64>(instance_capacity_) * sizeof(GpuSproutPoint));
        }
        commands.buffer_barrier(*gpu_->counts, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::HostRead);
    });
    if (!recorded) {
        return false;
    }
    if (!readback()) {
        return false;
    }
    used_gpu_ = true;
    return true;
}

bool GpuSproutScatter::run_cpu(std::string* error) {
    u32 accepted = 0;
    if (!evaluate_sprout_scatter_cpu(desc_.params, desc_.height_field, points_, &accepted, error)) {
        return false;
    }
    accepted_count_ = accepted;
    instance_count_ = static_cast<u32>(points_.size());
    used_gpu_ = false;
    dispatch_count_ = 0;
    return true;
}

bool GpuSproutScatter::dispatch() {
    if (!valid_) {
        return false;
    }
    committed_.clear();
    commit_cursor_ = 0;
    points_.clear();
    accepted_count_ = 0;
    instance_count_ = 0;
    used_gpu_ = false;
    if (cpu_fallback_ || gpu_ == nullptr || device_ == nullptr) {
        std::string error;
        if (!run_cpu(&error)) {
            error_ = error;
            return false;
        }
        return true;
    }
    if (!run_gpu()) {
        WHALE_LOG_WARN("sprout", "GPU scatter submission or readback failed; using the CPU path");
        if (!run_cpu(&error_)) {
            return false;
        }
        cpu_fallback_ = true;
    }
    return true;
}

u32 GpuSproutScatter::pending_commit() const {
    return instance_count_ > committed_.size()
               ? instance_count_ - static_cast<u32>(committed_.size())
               : 0u;
}

u32 GpuSproutScatter::commit_frame(u32 max_instances, f64 budget_ms) {
    const u32 pending = pending_commit();
    const u32 cap = std::min(max_instances, pending);
    if (cap == 0u) {
        return 0u;
    }
    const u32 start_index = static_cast<u32>(committed_.size());
    const auto start = std::chrono::steady_clock::now();
    std::vector<GpuSproutDraw> batch;
    batch.reserve(cap);
    u32 committed = 0;
    while (committed < cap) {
        const u32 index = start_index + committed;
        const GpuSproutInstance instance = sprout_make_instance(points_[index], desc_.params);
        committed_.push_back(instance);
        batch.push_back(sprout_make_draw(instance));
        ++committed;
        if (committed >= cap) {
            break;
        }
        const f64 elapsed = std::chrono::duration<f64, std::milli>(
                                std::chrono::steady_clock::now() - start)
                                .count();
        if (elapsed >= budget_ms) {
            break;
        }
    }
    if (gpu_ != nullptr && gpu_->draws && !batch.empty()) {
        if (!gpu_->draws->write(batch.data(), batch.size() * sizeof(GpuSproutDraw),
                                static_cast<u64>(start_index) * sizeof(GpuSproutDraw))) {
            error_ = "sprout scatter: draw buffer write failed";
        }
    }
    commit_cursor_ = static_cast<u32>(committed_.size());
    return committed;
}

u32 GpuSproutScatter::commit_frame() {
    return commit_frame(desc_.commit_max_per_frame, desc_.commit_budget_ms);
}

const rhi::Buffer* GpuSproutScatter::point_buffer() const {
    return gpu_ != nullptr ? gpu_->points.get() : nullptr;
}

const rhi::Buffer* GpuSproutScatter::draw_buffer() const {
    return gpu_ != nullptr ? gpu_->draws.get() : nullptr;
}

const rhi::Buffer* GpuSproutScatter::count_buffer() const {
    return gpu_ != nullptr ? gpu_->counts.get() : nullptr;
}

} // namespace whale::renderer
