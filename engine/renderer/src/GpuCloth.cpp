#include "whale/renderer/GpuCloth.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

constexpr u32 kWorkgroup = 64;
constexpr u32 kInvalidVertex = 0xFFFFFFFFu;
constexpr u32 kMaxColliders = 64;

enum class Mode : u32 {
    Normals = 0,
    Integrate = 1,
    ResetLambda = 2,
    Solve = 3,
    Collide = 4,
    Tether = 5,
    AnimDrive = 6,
    Clamp = 7,
    Velocity = 8,
};

// std430, 80 B. Mirrors VertexState in shaders/glsl/cloth_sim.comp.
struct GpuVertexState {
    Vec4 previous;
    Vec4 velocity;
    Vec4 goal;
    Vec4 normal;
    u32 pin = 0;
    u32 anim_weight_bits = 0;
    u32 tether_anchor = kInvalidVertex;
    u32 tether_length_bits = 0;
};
static_assert(sizeof(GpuVertexState) == 80, "GpuVertexState must match the shader");

// std430, 32 B.
struct GpuConstraint {
    u32 a = 0;
    u32 b = 0;
    f32 rest_length = 0.0f;
    f32 compliance = 0.0f;
    f32 lambda = 0.0f;
    f32 last_delta = 0.0f;
    u32 kind = 0;
    u32 pad = 0;
};
static_assert(sizeof(GpuConstraint) == 32, "GpuConstraint must match the shader");

// std430, 64 B.
struct GpuCollider {
    Vec4 a_radius;
    Vec4 b_offset;
    Vec4 normal_kind;
    Vec4 misc;
};
static_assert(sizeof(GpuCollider) == 64, "GpuCollider must match the shader");

// std430, 8 B; triangle entry range per vertex.
struct GpuTriRange {
    u32 begin = 0;
    u32 end = 0;
};
static_assert(sizeof(GpuTriRange) == 8, "GpuTriRange must match the shader");

// std430, 8 B; one colour batch in the solver order array.
struct GpuColorRange {
    u32 offset = 0;
    u32 count = 0;
};
static_assert(sizeof(GpuColorRange) == 8, "GpuColorRange must match the shader");

// 80 B push block. Mirrors ClothPush in cloth_sim.comp.
struct ClothPush {
    u32 mode = 0;
    u32 count = 0;
    u32 collider_count = 0;
    u32 constraint_offset = 0;
    Vec4 gravity_dt;
    Vec4 wind_drag;
    Vec4 tunables;
    Vec4 collision;
};
static_assert(sizeof(ClothPush) == 80, "ClothPush must match the shader");

f32 elapsed_ms(std::chrono::steady_clock::time_point start) {
    return static_cast<f32>(
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

template<typename T>
std::unique_ptr<rhi::Buffer> make_storage(rhi::Device& device, const std::vector<T>& values) {
    const u32 dummy = 0;
    if (values.empty()) {
        return device.create_buffer(&dummy, sizeof(dummy), rhi::BufferUsage::Storage);
    }
    return device.create_buffer(values.data(), values.size() * sizeof(T), rhi::BufferUsage::Storage);
}

} // namespace

struct GpuClothSolver::GpuState {
    // Everything a frame slot needs to own exclusively. The shared simulation
    // buffers (positions, state, constraints) are serialised by the single
    // graphics/compute queue, but host-visible goal/collider writes and staging
    // readbacks must not alias a submission that may still be in flight.
    struct Slot {
        std::unique_ptr<rhi::Buffer> goal;
        std::unique_ptr<rhi::Buffer> colliders;
        std::unique_ptr<rhi::Buffer> position_staging;
        std::unique_ptr<rhi::Buffer> state_staging;
        u64 recorded_frame = 0;
        u64 recorded_step = 0;
        bool pending = false;
        bool drop_logged = false;
        // Set on import and on set_colliders. Only the slot being recorded is
        // written, so a host write never races a submission still using another
        // slot's collider buffer.
        bool colliders_dirty = true;
    };

    std::unique_ptr<rhi::Buffer> positions[2];
    std::unique_ptr<rhi::Buffer> state;
    std::unique_ptr<rhi::Buffer> constraints;
    std::unique_ptr<rhi::Buffer> order;
    std::unique_ptr<rhi::Buffer> color_ranges;
    std::unique_ptr<rhi::Buffer> tri_ranges;
    std::unique_ptr<rhi::Buffer> tri_entries;
    std::unique_ptr<rhi::Buffer> contacts;

    std::vector<Slot> slots;
    std::vector<GpuColorRange> solve_batches;
    std::vector<GpuColorRange> clamp_batches;
    std::vector<Vec4> goal_data;
    std::vector<GpuCollider> collider_data;
    std::vector<Vec4> readback_positions;
    std::vector<GpuVertexState> readback_state;

    u32 vertex_count = 0;
    u32 constraint_count = 0;
    u32 entry_count = 0;
    u32 collider_count = 0;
};

GpuClothSolver::GpuClothSolver() = default;

GpuClothSolver::~GpuClothSolver() {
    destroy();
}

void GpuClothSolver::destroy_gpu() {
    // Any recorded slot may still reference these buffers. A destructor or a
    // failed create is the only place the solver blocks; the per-frame path
    // never does.
    if (device_ != nullptr && gpu_ != nullptr) {
        ++blocking_sync_count_;
        device_->wait_idle();
    }
    sets_.clear();
    pipeline_.reset();
    layout_.reset();
    gpu_.reset();
    device_ = nullptr;
    gpu_enabled_ = false;
    used_gpu_ = false;
    import_needed_ = true;
    force_wait_on_import_ = false;
    current_position_ = 0;
    current_slot_ = 0;
    resolved_frame_ = 0;
    resolved_steps_ = 0;
    recorded_steps_ = 0;
    resolved_valid_ = false;
    dropped_slots_ = 0;
    drop_logged_ = false;
    last_submit_readback_ms_ = 0.0f;
    last_record_ms_ = 0.0f;
    last_resolve_ms_ = 0.0f;
}

void GpuClothSolver::destroy() {
    destroy_gpu();
    cloth_.clear();
    positions_.clear();
    normals_.clear();
    velocities_.clear();
    params_ = cloth::ClothParams{};
    last_step_ms_ = 0.0f;
    dispatch_count_ = 0;
    error_.clear();
}

bool GpuClothSolver::create(rhi::Device* device, const GpuClothSolverDesc& desc, std::string* error) {
    destroy();
    params_ = desc.params;
    frame_slots_ = std::clamp(desc.frame_slots, kGpuClothFrameSlots, kGpuClothMaxFrameSlots);
    if (!cloth_.build(desc.mesh, desc.params)) {
        set_error(error, "cloth build failed");
        return false;
    }
    positions_ = cloth_.positions();
    normals_ = cloth_.normals();
    velocities_ = cloth_.velocities();

    if (device == nullptr || !desc.enable_gpu) {
        return true;
    }
    if (!device->capabilities().compute) {
        error_ = "compute is unavailable; using the CPU cloth solver";
        set_error(error, error_);
        return true;
    }
    if (!create_gpu(*device, desc.shader_directory, error)) {
        error_ = (error != nullptr && !error->empty()) ? *error : "GPU cloth creation failed";
        WHALE_LOG_WARN("cloth", "{}; falling back to the CPU solver", error_);
        destroy_gpu();
        return true;
    }
    return true;
}

void GpuClothSolver::build_constraint_buffers() {
    const u32 vertex_count = cloth_.vertex_count();
    const auto& indices = cloth_.indices();

    std::vector<GpuConstraint> constraints;
    std::vector<u32> edge_indices;
    std::vector<u32> shear_indices;
    std::vector<u32> bend_indices;

    for (const cloth::Constraint& source : cloth_.constraints()) {
        GpuConstraint target;
        target.a = source.a;
        target.b = source.b;
        target.rest_length = source.rest_length;
        target.compliance = source.compliance;
        target.kind = static_cast<u32>(source.kind);
        const u32 index = static_cast<u32>(constraints.size());
        constraints.push_back(target);
        if (source.kind == cloth::ConstraintKind::Edge) {
            edge_indices.push_back(index);
        } else {
            shear_indices.push_back(index);
        }
    }
    for (const cloth::BendConstraint& source : cloth_.bend_constraints()) {
        GpuConstraint target;
        target.a = source.a;
        target.b = source.b;
        target.rest_length = source.rest_length;
        target.compliance = source.compliance;
        target.kind = 2u;
        bend_indices.push_back(static_cast<u32>(constraints.size()));
        constraints.push_back(target);
    }

    // Greedy constraint colouring. Constraints that share a particle receive
    // different colours, so one colour batch can write both endpoints in place
    // without atomics and without the over-relaxation of a Jacobi sum.
    std::vector<std::vector<u32>> vertex_colors(vertex_count);
    std::vector<u32> constraint_colors(constraints.size(), 0u);
    u32 color_count = 0;
    auto color_family = [&](const std::vector<u32>& family) {
        for (u32 index : family) {
            const GpuConstraint& constraint = constraints[index];
            const std::vector<u32>& a_colors = vertex_colors[constraint.a];
            const std::vector<u32>& b_colors = vertex_colors[constraint.b];
            u32 color = 0;
            for (;; ++color) {
                const bool used_a = std::find(a_colors.begin(), a_colors.end(), color) != a_colors.end();
                const bool used_b = std::find(b_colors.begin(), b_colors.end(), color) != b_colors.end();
                if (!used_a && !used_b) {
                    break;
                }
            }
            constraint_colors[index] = color;
            vertex_colors[constraint.a].push_back(color);
            vertex_colors[constraint.b].push_back(color);
            color_count = std::max(color_count, color + 1u);
        }
    };
    color_family(edge_indices);
    color_family(shear_indices);
    color_family(bend_indices);

    std::vector<u32> order;
    std::vector<GpuColorRange> solve_batches;
    std::vector<GpuColorRange> clamp_batches;
    auto append_family = [&](const std::vector<u32>& family, bool clampable) {
        std::vector<std::vector<u32>> buckets(color_count);
        for (u32 index : family) {
            buckets[constraint_colors[index]].push_back(index);
        }
        for (std::vector<u32>& bucket : buckets) {
            if (bucket.empty()) {
                continue;
            }
            GpuColorRange range;
            range.offset = static_cast<u32>(order.size());
            range.count = static_cast<u32>(bucket.size());
            for (u32 index : bucket) {
                order.push_back(index);
            }
            solve_batches.push_back(range);
            if (clampable) {
                clamp_batches.push_back(range);
            }
        }
    };
    append_family(edge_indices, true);
    append_family(shear_indices, true);
    append_family(bend_indices, false);

    std::vector<GpuTriRange> tri_ranges(vertex_count);
    std::vector<u32> tri_entries;
    std::vector<std::vector<u32>> triangle_adj(vertex_count);
    for (usize triangle = 0; triangle + 2 < indices.size(); triangle += 3) {
        const u32 tri = static_cast<u32>(triangle / 3);
        triangle_adj[indices[triangle]].push_back(tri);
        triangle_adj[indices[triangle + 1]].push_back(tri);
        triangle_adj[indices[triangle + 2]].push_back(tri);
    }
    for (u32 vertex = 0; vertex < vertex_count; ++vertex) {
        tri_ranges[vertex].begin = static_cast<u32>(tri_entries.size());
        for (u32 triangle : triangle_adj[vertex]) {
            const usize base = static_cast<usize>(triangle) * 3u;
            tri_entries.push_back(indices[base]);
            tri_entries.push_back(indices[base + 1u]);
            tri_entries.push_back(indices[base + 2u]);
        }
        tri_ranges[vertex].end = static_cast<u32>(tri_entries.size());
    }

    std::vector<u32> color_data;
    for (const GpuColorRange& range : solve_batches) {
        color_data.push_back(range.offset);
        color_data.push_back(range.count);
    }

    gpu_->vertex_count = vertex_count;
    gpu_->constraint_count = static_cast<u32>(constraints.size());
    gpu_->entry_count = static_cast<u32>(order.size());
    gpu_->solve_batches = solve_batches;
    gpu_->clamp_batches = clamp_batches;
    gpu_->constraints = make_storage(*device_, constraints);
    gpu_->order = make_storage(*device_, order);
    gpu_->color_ranges = make_storage(*device_, color_data);
    gpu_->tri_ranges = make_storage(*device_, tri_ranges);
    gpu_->tri_entries = make_storage(*device_, tri_entries);
}

bool GpuClothSolver::import_cpu_state() {
    if (gpu_ == nullptr || device_ == nullptr) {
        return false;
    }
    // A teleport or reset rebuilds every buffer. Wait once so no recorded slot
    // still references the old allocation; the per-frame path never calls this.
    if (pending_slot_count() > 0 || force_wait_on_import_) {
        ++blocking_sync_count_;
        device_->wait_idle();
        force_wait_on_import_ = false;
    }

    const u32 count = cloth_.vertex_count();
    const auto& positions = cloth_.positions();
    const auto& goal = cloth_.goal_positions();
    const auto& normals = cloth_.normals();
    const auto& velocities = cloth_.velocities();
    const auto& pins = cloth_.pins();
    const auto& animation = cloth_.animation_weights();
    const auto& tether_anchors = cloth_.tethers();
    const auto& tether_lengths = cloth_.tether_lengths();

    std::vector<Vec4> position_data(count);
    std::vector<GpuVertexState> state_data(count);
    for (u32 i = 0; i < count; ++i) {
        position_data[i] = Vec4(positions[i], 0.0f);
        GpuVertexState& state = state_data[i];
        state.previous = Vec4(positions[i], 0.0f);
        state.velocity = Vec4(velocities[i], 0.0f);
        state.goal = Vec4(goal[i], 0.0f);
        state.normal = Vec4(normals[i], 0.0f);
        state.pin = pins[i] != 0 ? 1u : 0u;
        state.anim_weight_bits = std::bit_cast<u32>(i < animation.size() ? animation[i] : 0.0f);
        state.tether_anchor = i < tether_anchors.size() ? tether_anchors[i] : kInvalidVertex;
        state.tether_length_bits = std::bit_cast<u32>(i < tether_lengths.size() ? tether_lengths[i] : 0.0f);
    }

    gpu_->goal_data.assign(count, Vec4());
    for (u32 i = 0; i < count; ++i) {
        gpu_->goal_data[i] = Vec4(goal[i], 0.0f);
    }

    gpu_->positions[0] = make_storage(*device_, position_data);
    gpu_->positions[1] = make_storage(*device_, position_data);
    gpu_->state = make_storage(*device_, state_data);
    std::vector<Vec4> zeros(count);
    gpu_->contacts = make_storage(*device_, zeros);
    if (!gpu_->positions[0] || !gpu_->positions[1] || !gpu_->state || !gpu_->contacts) {
        return false;
    }

    if (gpu_->collider_data.size() < kMaxColliders) {
        gpu_->collider_data.resize(kMaxColliders);
    }
    gpu_->slots.clear();
    gpu_->slots.reserve(frame_slots_);
    // Value-initialised so a slot that has not recorded yet reads a disabled
    // collider (misc.z == 0) instead of whatever the driver left in the memory.
    const std::vector<GpuCollider> empty_colliders(kMaxColliders);
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        GpuState::Slot entry;
        entry.goal = device_->create_buffer(gpu_->goal_data.data(), gpu_->goal_data.size() * sizeof(Vec4),
                                           rhi::BufferUsage::StorageDynamic);
        entry.colliders = device_->create_buffer(empty_colliders.data(),
                                                 empty_colliders.size() * sizeof(GpuCollider),
                                                 rhi::BufferUsage::StorageDynamic);
        entry.position_staging =
            device_->create_buffer(nullptr, static_cast<u64>(count) * sizeof(Vec4), rhi::BufferUsage::Staging);
        entry.state_staging = device_->create_buffer(nullptr, static_cast<u64>(count) * sizeof(GpuVertexState),
                                                     rhi::BufferUsage::Staging);
        if (!entry.goal || !entry.colliders || !entry.position_staging || !entry.state_staging) {
            gpu_->slots.clear();
            return false;
        }
        gpu_->slots.push_back(std::move(entry));
    }

    // A reset/teleport must not let a pre-teleport readback or parity leak into
    // the new history. Buffers are rebuilt and the display state restarts from
    // the CPU's freshly imported pose.
    current_position_ = 0;
    current_slot_ = 0;
    resolved_frame_ = 0;
    resolved_steps_ = 0;
    recorded_steps_ = 0;
    resolved_valid_ = false;
    dropped_slots_ = 0;
    drop_logged_ = false;
    import_needed_ = false;
    used_gpu_ = false;
    positions_ = cloth_.positions();
    normals_ = cloth_.normals();
    velocities_ = cloth_.velocities();
    write_descriptor_sets();
    return true;
}

void GpuClothSolver::upload_goal(u32 slot) {
    if (gpu_ == nullptr || slot >= gpu_->slots.size() || !gpu_->slots[slot].goal) {
        return;
    }
    const auto& goal = cloth_.goal_positions();
    if (goal.size() != gpu_->goal_data.size()) {
        return;
    }
    for (usize i = 0; i < goal.size(); ++i) {
        gpu_->goal_data[i] = Vec4(goal[i], 0.0f);
    }
    gpu_->slots[slot].goal->write(gpu_->goal_data.data(), gpu_->goal_data.size() * sizeof(Vec4));
}

void GpuClothSolver::upload_colliders(u32 slot) {
    if (gpu_ == nullptr || device_ == nullptr || slot >= gpu_->slots.size() ||
        !gpu_->slots[slot].colliders) {
        return;
    }
    const auto& source = cloth_.colliders();
    const usize count = std::min<usize>(source.size(), kMaxColliders);
    gpu_->collider_data.resize(std::max<usize>(kMaxColliders, count), GpuCollider{});
    for (usize i = 0; i < count; ++i) {
        const cloth::Collider& collider = source[i];
        GpuCollider target;
        target.a_radius = Vec4(collider.a, collider.radius);
        target.b_offset = Vec4(collider.b, collider.offset);
        target.normal_kind = Vec4(collider.normal, static_cast<f32>(collider.kind));
        target.misc = Vec4(params_.thickness, params_.friction, collider.enabled ? 1.0f : 0.0f, 0.0f);
        gpu_->collider_data[i] = target;
    }
    gpu_->collider_count = static_cast<u32>(count);
    if (count > 0) {
        gpu_->slots[slot].colliders->write(gpu_->collider_data.data(),
                                          gpu_->collider_data.size() * sizeof(GpuCollider));
    }
    gpu_->slots[slot].colliders_dirty = false;
}

void GpuClothSolver::write_descriptor_sets() {
    if (gpu_ == nullptr || gpu_->slots.size() != frame_slots_ || !gpu_->state || !gpu_->constraints ||
        !gpu_->order || !gpu_->color_ranges || !gpu_->tri_ranges || !gpu_->tri_entries ||
        !gpu_->contacts || !gpu_->positions[0] || !gpu_->positions[1]) {
        return;
    }
    if (sets_.size() != static_cast<usize>(frame_slots_) * 2u) {
        return;
    }
    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        const GpuState::Slot& resources = gpu_->slots[slot];
        if (!resources.goal || !resources.colliders) {
            continue;
        }
        for (u32 parity = 0; parity < 2; ++parity) {
            rhi::DescriptorSet& set = *sets_[static_cast<usize>(slot) * 2u + parity];
            const u32 index = parity;
            set.write_storage_buffer(0, *gpu_->positions[index]);
            set.write_storage_buffer(1, *gpu_->positions[index ^ 1u]);
            set.write_storage_buffer(2, *gpu_->state);
            set.write_storage_buffer(3, *gpu_->constraints);
            set.write_storage_buffer(4, *gpu_->order);
            set.write_storage_buffer(5, *gpu_->color_ranges);
            set.write_storage_buffer(6, *resources.colliders);
            set.write_storage_buffer(7, *gpu_->contacts);
            set.write_storage_buffer(8, *resources.goal);
            set.write_storage_buffer(9, *gpu_->tri_ranges);
            set.write_storage_buffer(10, *gpu_->tri_entries);
        }
    }
}

bool GpuClothSolver::create_gpu(rhi::Device& device, const std::filesystem::path& shader_directory,
                                std::string* error) {
    const std::vector<u8> code = read_binary_file(shader_directory / "cloth_sim.comp.spv");
    if (code.empty()) {
        set_error(error, "missing cloth_sim.comp.spv in " + shader_directory.string());
        return false;
    }

    device_ = &device;
    gpu_ = std::make_unique<GpuState>();
    build_constraint_buffers();
    if (!gpu_->constraints || !gpu_->order || !gpu_->color_ranges || !gpu_->tri_ranges ||
        !gpu_->tri_entries) {
        set_error(error, "failed to create cloth constraint buffers");
        return false;
    }
    if (!import_cpu_state()) {
        set_error(error, "failed to import the CPU cloth state");
        return false;
    }

    const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {9, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {10, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    layout_ = device.create_descriptor_set_layout(
        std::span<const rhi::DescriptorBinding>(bindings, std::size(bindings)));
    if (!layout_) {
        set_error(error, "failed to create the cloth descriptor layout");
        return false;
    }

    sets_.reserve(static_cast<usize>(frame_slots_) * 2u);
    for (u32 index = 0; index < frame_slots_ * 2u; ++index) {
        auto set = device.create_descriptor_set(*layout_);
        if (!set) {
            set_error(error, "failed to allocate cloth descriptor sets");
            return false;
        }
        sets_.push_back(std::move(set));
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(ClothPush);
    pipeline_desc.name = "cloth-sim";
    pipeline_ = device.create_compute_pipeline(pipeline_desc);
    if (!pipeline_) {
        set_error(error, "failed to create the cloth compute pipeline");
        return false;
    }

    for (u32 slot = 0; slot < frame_slots_; ++slot) {
        upload_colliders(slot);
    }
    write_descriptor_sets();
    WHALE_LOG_INFO("cloth",
                 "GPU cloth: {} vertices, {} constraints, {} solve colour batches, {} clamp batches, "
                 "{} frame slot(s)",
                 gpu_->vertex_count, gpu_->constraint_count, static_cast<u32>(gpu_->solve_batches.size()),
                 static_cast<u32>(gpu_->clamp_batches.size()), frame_slots_);
    gpu_enabled_ = true;
    used_gpu_ = false;
    return true;
}

bool GpuClothSolver::set_enabled(bool enabled) {
    if (enabled) {
        if (!pipeline_ || !gpu_) {
            return false;
        }
        if (!gpu_enabled_) {
            import_needed_ = true;
        }
        gpu_enabled_ = true;
        return true;
    }
    if (gpu_enabled_ && used_gpu_) {
        // Disabling is a control-plane event; wait once so a pending slot's
        // readback can be adopted before the CPU takes over.
        if (device_ != nullptr && pending_slot_count() > 0) {
            ++blocking_sync_count_;
            device_->wait_idle();
            for (u32 slot = 0; slot < frame_slots_; ++slot) {
                (void)resolve_readback(slot);
            }
        }
        cloth_.adopt_state(positions_, velocities_, last_step_ms_);
    }
    gpu_enabled_ = false;
    return true;
}

void GpuClothSolver::set_colliders(std::span<const cloth::Collider> colliders) {
    cloth_.set_colliders(colliders);
    if (gpu_ != nullptr) {
        for (GpuState::Slot& slot : gpu_->slots) {
            slot.colliders_dirty = true;
        }
    }
}

void GpuClothSolver::set_goal_positions(std::span<const Vec3> positions, bool teleport) {
    const u32 resets = cloth_.stats().resets;
    cloth_.set_goal_positions(positions, teleport);
    if (teleport || cloth_.stats().resets != resets) {
        import_needed_ = true;
        discard_pending_state();
    }
}

void GpuClothSolver::set_goal(std::span<const Mat4> skinning_matrices, bool teleport) {
    const u32 resets = cloth_.stats().resets;
    cloth_.set_goal(skinning_matrices, teleport);
    if (teleport || cloth_.stats().resets != resets) {
        import_needed_ = true;
        discard_pending_state();
    }
}

void GpuClothSolver::reset() {
    cloth_.reset();
    import_needed_ = true;
    discard_pending_state();
}

void GpuClothSolver::discard_pending_state() {
    if (gpu_ != nullptr) {
        bool had_pending = false;
        for (GpuState::Slot& slot : gpu_->slots) {
            had_pending = had_pending || slot.pending;
            slot.pending = false;
            slot.drop_logged = false;
        }
        // The discarded submission may still be executing; the next import must
        // wait once before rebuilding the buffers it references.
        force_wait_on_import_ = force_wait_on_import_ || had_pending;
    }
    resolved_valid_ = false;
    resolved_steps_ = 0;
    used_gpu_ = false;
    positions_ = cloth_.positions();
    normals_ = cloth_.normals();
    velocities_ = cloth_.velocities();
}

void GpuClothSolver::step_cpu(f32 dt) {
    const auto start = std::chrono::steady_clock::now();
    cloth_.step(dt);
    last_step_ms_ = elapsed_ms(start);
    used_gpu_ = false;
    dispatch_count_ = 0;
}

void GpuClothSolver::step(f32 dt) {
    if (!cloth_.valid()) {
        return;
    }
    if (!gpu_enabled_ || !pipeline_ || !gpu_) {
        step_cpu(dt);
        return;
    }
    step_gpu(dt);
}

bool GpuClothSolver::record_commands(rhi::CommandList& commands, u32 slot, f32 dt,
                                     u32& dispatch_count) {
    upload_goal(slot);
    if (gpu_->slots[slot].colliders_dirty) {
        upload_colliders(slot);
    }

    const cloth::ClothParams& params = cloth_.params();
    params_ = params;
    const u32 substeps = std::clamp(params.substeps, 1u, 16u);
    const u32 iterations = std::clamp(params.iterations, 1u, 32u);
    const f32 substep_dt = dt / static_cast<f32>(substeps);
    const u32 vertex_count = gpu_->vertex_count;
    const u32 constraint_count = gpu_->constraint_count;
    const u32 vertex_groups = (vertex_count + kWorkgroup - 1u) / kWorkgroup;
    const u32 constraint_groups = (constraint_count + kWorkgroup - 1u) / kWorkgroup;

    ClothPush base;
    base.gravity_dt = Vec4(params.gravity, substep_dt);
    base.wind_drag = Vec4(params.wind, params.wind_drag);
    base.tunables = Vec4(params.air_drag, params.damping, params.max_acceleration, params.max_speed);
    base.collision = Vec4(params.thickness, params.friction, params.max_stretch, params.anim_drive_stiffness);
    base.collider_count = gpu_->collider_count;
    base.constraint_offset = 0;

    dispatch_count = 0;
    u32 current = current_position_;
    const rhi::DescriptorSet* slot_sets[2] = {
        sets_[static_cast<usize>(slot) * 2u + 0u].get(),
        sets_[static_cast<usize>(slot) * 2u + 1u].get(),
    };

    commands.bind_compute_pipeline(*pipeline_);
    u32 bound_source = 0xFFFFFFFFu;
    auto dispatch = [&](Mode mode, u32 source, u32 count, u32 groups, f32 step_dt, u32 offset = 0) {
        if (count == 0 || groups == 0) {
            return;
        }
        ClothPush push = base;
        push.mode = static_cast<u32>(mode);
        push.count = count;
        push.constraint_offset = offset;
        push.gravity_dt.w = step_dt;
        if (bound_source != source) {
            commands.bind_compute_descriptor_set(0, *slot_sets[source]);
            bound_source = source;
        }
        commands.push_compute_constants(&push, sizeof(push));
        commands.dispatch(groups);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
        ++dispatch_count;
    };
    auto dispatch_batches = [&](Mode mode, u32 source, const std::vector<GpuColorRange>& batches,
                                f32 step_dt) {
        for (const GpuColorRange& batch : batches) {
            const u32 groups = (batch.count + kWorkgroup - 1u) / kWorkgroup;
            dispatch(mode, source, batch.count, groups, step_dt, batch.offset);
        }
    };

    for (u32 substep = 0; substep < substeps; ++substep) {
        dispatch(Mode::Normals, current, vertex_count, vertex_groups, substep_dt);
        dispatch(Mode::Integrate, current, vertex_count, vertex_groups, substep_dt);
        current ^= 1u;

        dispatch(Mode::ResetLambda, current, constraint_count, constraint_groups, substep_dt);
        for (u32 iteration = 0; iteration < iterations; ++iteration) {
            dispatch_batches(Mode::Solve, current, gpu_->solve_batches, substep_dt);
            dispatch(Mode::Collide, current, vertex_count, vertex_groups, substep_dt);
        }

        dispatch(Mode::Tether, current, vertex_count, vertex_groups, substep_dt);
        dispatch(Mode::AnimDrive, current, vertex_count, vertex_groups,
                 substep_dt * static_cast<f32>(iterations));
        for (u32 pass = 0; pass < 2u; ++pass) {
            dispatch_batches(Mode::Clamp, current, gpu_->clamp_batches, substep_dt);
        }
        dispatch(Mode::Collide, current, vertex_count, vertex_groups, substep_dt);
        dispatch(Mode::Velocity, current, vertex_count, vertex_groups, substep_dt);
    }

    // Normals for the frame come from the final positions, not the last
    // substep's first pass.
    dispatch(Mode::Normals, current, vertex_count, vertex_groups, substep_dt);

    const GpuState::Slot& resources = gpu_->slots[slot];
    commands.buffer_barrier(*gpu_->positions[current], rhi::BufferAccess::ShaderWrite,
                            rhi::BufferAccess::TransferRead);
    commands.copy_buffer(*gpu_->positions[current], *resources.position_staging,
                         static_cast<u64>(vertex_count) * sizeof(Vec4));
    commands.buffer_barrier(*gpu_->state, rhi::BufferAccess::ShaderWrite,
                            rhi::BufferAccess::TransferRead);
    commands.copy_buffer(*gpu_->state, *resources.state_staging,
                         static_cast<u64>(vertex_count) * sizeof(GpuVertexState));

    current_position_ = current;
    return true;
}

bool GpuClothSolver::record(rhi::CommandList& commands, u32 slot, f32 dt) {
    if (!cloth_.valid() || !gpu_enabled_ || !pipeline_ || !gpu_ || device_ == nullptr) {
        return false;
    }
    if (slot >= frame_slots_) {
        error_ = "cloth frame slot out of range";
        return false;
    }
    if (!(dt > 0.0f) || !std::isfinite(dt)) {
        dispatch_count_ = 0;
        last_record_ms_ = 0.0f;
        return true;
    }
    if (gpu_->slots[slot].pending) {
        // The previous submission that used this slot has not been resolved.
        // Recording over its staging buffer would corrupt the readback.
        error_ = "cloth frame slot still has an unresolved readback";
        return false;
    }

    const auto start = std::chrono::steady_clock::now();
    if (import_needed_ && !import_cpu_state()) {
        error_ = "failed to re-import the CPU cloth state";
        last_record_ms_ = elapsed_ms(start);
        return false;
    }

    u32 dispatches = 0;
    if (!record_commands(commands, slot, std::min(dt, 1.0f / 30.0f), dispatches)) {
        error_ = "failed to record the cloth dispatch loop";
        last_record_ms_ = elapsed_ms(start);
        return false;
    }
    dispatch_count_ = dispatches;
    GpuState::Slot& resources = gpu_->slots[slot];
    resources.pending = true;
    resources.drop_logged = false;
    resources.recorded_frame = device_->frame_index();
    resources.recorded_step = ++recorded_steps_;
    used_gpu_ = true;
    last_record_ms_ = elapsed_ms(start);
    return true;
}

void GpuClothSolver::note_dropped_slot(u32 slot) {
    if (gpu_ == nullptr || slot >= gpu_->slots.size()) {
        return;
    }
    GpuState::Slot& resources = gpu_->slots[slot];
    if (resources.drop_logged) {
        return;
    }
    resources.drop_logged = true;
    ++dropped_slots_;
    if (!drop_logged_ && resolved_valid_) {
        drop_logged_ = true;
        WHALE_LOG_WARN("cloth",
                     "cloth readback slot {} missed frame {}'s fence; reusing the last resolved state",
                     slot, resources.recorded_frame);
    }
}

void GpuClothSolver::begin_frame(u32 slot) {
    current_slot_ = slot;
    if (gpu_ == nullptr || device_ == nullptr || slot >= frame_slots_) {
        return;
    }

    // Newest first, so a completed previous frame wins over an older result.
    std::array<u32, kGpuClothMaxFrameSlots> order{};
    for (u32 i = 0; i < frame_slots_; ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.begin() + frame_slots_, [&](u32 a, u32 b) {
        return gpu_->slots[a].recorded_frame > gpu_->slots[b].recorded_frame;
    });

    for (u32 i = 0; i < frame_slots_; ++i) {
        const u32 index = order[i];
        GpuState::Slot& resources = gpu_->slots[index];
        if (!resources.pending) {
            continue;
        }
        if (resolved_valid_ && resources.recorded_frame <= resolved_frame_) {
            // A newer result has already been adopted; release the slot without
            // replacing the display state with an older frame.
            resources.pending = false;
            resources.drop_logged = false;
            continue;
        }
        if (device_->frame_completed(resources.recorded_frame)) {
            (void)resolve_readback(index);
            continue;
        }
        note_dropped_slot(index);
    }
}

bool GpuClothSolver::resolve_readback(u32 slot) {
    if (gpu_ == nullptr || device_ == nullptr || slot >= frame_slots_) {
        return false;
    }
    GpuState::Slot& resources = gpu_->slots[slot];
    if (!resources.pending) {
        return false;
    }
    if (resolved_valid_ && resources.recorded_frame <= resolved_frame_) {
        resources.pending = false;
        resources.drop_logged = false;
        return false;
    }
    if (!device_->frame_completed(resources.recorded_frame)) {
        note_dropped_slot(slot);
        return false;
    }

    const auto start = std::chrono::steady_clock::now();
    const u32 count = gpu_->vertex_count;
    gpu_->readback_positions.resize(count);
    gpu_->readback_state.resize(count);
    const u64 position_bytes = static_cast<u64>(count) * sizeof(Vec4);
    const u64 state_bytes = static_cast<u64>(count) * sizeof(GpuVertexState);
    if (!resources.position_staging->read(gpu_->readback_positions.data(), position_bytes) ||
        !resources.state_staging->read(gpu_->readback_state.data(), state_bytes)) {
        resources.pending = false;
        resources.drop_logged = false;
        if (!drop_logged_) {
            drop_logged_ = true;
            WHALE_LOG_WARN("cloth", "cloth staging readback failed; reusing the last resolved state");
        }
        last_resolve_ms_ = elapsed_ms(start);
        return false;
    }

    positions_.resize(count);
    normals_.resize(count);
    velocities_.resize(count);
    for (u32 i = 0; i < count; ++i) {
        positions_[i] = gpu_->readback_positions[i].xyz();
        normals_[i] = gpu_->readback_state[i].normal.xyz();
        velocities_[i] = gpu_->readback_state[i].velocity.xyz();
    }

    const f32 resolve_ms = elapsed_ms(start);
    // Keep the CPU cloth in sync with the last resolved GPU state so toggling
    // set_enabled(false) resumes without a snap and stats stay meaningful. This
    // recomputes normals on the CPU, but resolve already walks every vertex.
    cloth_.adopt_state(positions_, velocities_, resolve_ms);

    resolved_frame_ = resources.recorded_frame;
    resolved_steps_ = resources.recorded_step;
    resolved_valid_ = true;
    resources.pending = false;
    resources.drop_logged = false;
    used_gpu_ = true;
    last_resolve_ms_ = resolve_ms;
    return true;
}

u32 GpuClothSolver::pending_slot_count() const noexcept {
    if (gpu_ == nullptr) {
        return 0;
    }
    u32 count = 0;
    for (const GpuState::Slot& slot : gpu_->slots) {
        count += slot.pending ? 1u : 0u;
    }
    return count;
}

u64 GpuClothSolver::recorded_frame(u32 slot) const noexcept {
    if (gpu_ == nullptr || slot >= gpu_->slots.size()) {
        return ~0ull;
    }
    return gpu_->slots[slot].recorded_frame;
}

void GpuClothSolver::step_gpu(f32 dt) {
    if (!(dt > 0.0f) || !std::isfinite(dt)) {
        last_step_ms_ = 0.0f;
        last_submit_readback_ms_ = 0.0f;
        dispatch_count_ = 0;
        used_gpu_ = false;
        return;
    }
    dt = std::min(dt, 1.0f / 30.0f);

    if (import_needed_ && !import_cpu_state()) {
        WHALE_LOG_WARN("cloth", "GPU import failed; using the CPU solver for this frame");
        step_cpu(dt);
        return;
    }
    // The synchronous path owns slot 0. If a caller mixed it with the async
    // path, retire the outstanding readbacks first instead of aliasing staging.
    if (pending_slot_count() > 0 && device_ != nullptr) {
        ++blocking_sync_count_;
        device_->wait_idle();
        for (GpuState::Slot& slot : gpu_->slots) {
            slot.pending = false;
            slot.drop_logged = false;
        }
    }

    const u32 vertex_count = gpu_->vertex_count;
    dispatch_count_ = 0;
    const auto start = std::chrono::steady_clock::now();

    const bool recorded = device_->submit_immediate([&](rhi::CommandList& commands) {
        u32 dispatches = 0;
        (void)record_commands(commands, 0, dt, dispatches);
        dispatch_count_ = dispatches;
    });

    if (!recorded) {
        WHALE_LOG_WARN("cloth", "GPU cloth submission failed; using the CPU solver for this frame");
        step_cpu(dt);
        return;
    }

    gpu_->readback_positions.resize(vertex_count);
    gpu_->readback_state.resize(vertex_count);
    const u64 position_bytes = static_cast<u64>(vertex_count) * sizeof(Vec4);
    const u64 state_bytes = static_cast<u64>(vertex_count) * sizeof(GpuVertexState);
    if (!gpu_->slots[0].position_staging->read(gpu_->readback_positions.data(), position_bytes) ||
        !gpu_->slots[0].state_staging->read(gpu_->readback_state.data(), state_bytes)) {
        WHALE_LOG_WARN("cloth", "GPU cloth readback failed; using the CPU solver for this frame");
        step_cpu(dt);
        return;
    }

    positions_.resize(vertex_count);
    normals_.resize(vertex_count);
    velocities_.resize(vertex_count);
    for (u32 i = 0; i < vertex_count; ++i) {
        positions_[i] = gpu_->readback_positions[i].xyz();
        normals_[i] = gpu_->readback_state[i].normal.xyz();
        velocities_[i] = gpu_->readback_state[i].velocity.xyz();
    }

    resolved_frame_ = device_->frame_index();
    resolved_steps_ = ++recorded_steps_;
    resolved_valid_ = true;
    used_gpu_ = true;
    last_submit_readback_ms_ = elapsed_ms(start);
    last_step_ms_ = last_submit_readback_ms_;
}

const Array<Vec3>& GpuClothSolver::positions() const noexcept {
    return used_gpu_ ? positions_ : cloth_.positions();
}

const Array<Vec3>& GpuClothSolver::normals() const noexcept {
    return used_gpu_ ? normals_ : cloth_.normals();
}

const Array<Vec3>& GpuClothSolver::velocities() const noexcept {
    return used_gpu_ ? velocities_ : cloth_.velocities();
}

} // namespace whale::renderer
