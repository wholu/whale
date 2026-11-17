#include "PbrLux.h"

#include "PbrSampleUtils.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace whale::pbr_sample {

LuxLane::LuxLane(rhi::Device& device, const AssetPaths& paths) : device_(device), paths_(paths) {}
LuxLane::~LuxLane() = default;

LuxCreateResult LuxLane::create(const LuxCreateInputs& inputs) {
    const renderer::lux::Capabilities caps = renderer::lux::query_capabilities(device_, true, false);
    if (!caps.usable()) {
        WHALE_LOG_WARN("app", "Lux is unavailable on this device; using the plain deferred path");
        return LuxCreateResult::Unavailable;
    }
    if (!pass.create(device_, paths_.shaders / "lux_lighting.comp.spv",
                     paths_.shaders / "lux_resolve.comp.spv", device_.frames_in_flight())) {
        WHALE_LOG_WARN("app", "failed to create the Lux pass; using the plain deferred path");
        return LuxCreateResult::Unavailable;
    }

    // Authored gobo patterns for the demo lights. Slot 1 is a spot ring, slot 2 is a point
    // checker/stripe pattern. The atlas stores sqrt(value); the shader squares the sample.
    const auto make_pattern = [](u32 size, bool rings) {
        renderer::light_function::Image image;
        image.width = size;
        image.height = size;
        image.texels.resize(static_cast<usize>(size) * size);
        for (u32 y = 0; y < size; ++y) {
            for (u32 x = 0; x < size; ++x) {
                const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(size) * 2.0f - 1.0f;
                const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(size) * 2.0f - 1.0f;
                f32 value = 0.0f;
                if (rings) {
                    const f32 radius = std::sqrt(u * u + v * v);
                    value = radius > 0.18f && radius < 0.82f
                                ? 0.25f + 0.75f * std::abs(std::sin(radius * 9.0f))
                                : 0.0f;
                } else {
                    value = (static_cast<u32>(std::floor((u + 1.0f) * 6.0f)) & 1u) == 0u ? 0.9f : 0.08f;
                    value *= std::clamp(1.4f - std::sqrt(u * u + v * v), 0.0f, 1.0f);
                }
                image.texels[static_cast<usize>(y) * size + x] =
                    static_cast<u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
            }
        }
        return image;
    };
    const u32 ring_slot = light_function_atlas.add(1u, make_pattern(64u, true));
    const u32 stripe_slot = light_function_atlas.add(2u, make_pattern(64u, false));
    if (ring_slot != 1u || stripe_slot != 2u) {
        WHALE_LOG_WARN("app", "failed to bake the demo light-function atlas");
    } else {
        light_function_atlas_texture = renderer::light_function::create_atlas_texture(
            device_, light_function_atlas.image(), "pbr_light_function_atlas");
        if (!light_function_atlas_texture) {
            WHALE_LOG_WARN("app", "failed to upload the demo light-function atlas");
        } else {
            WHALE_LOG_INFO("app", "Lux light functions: {}x{} atlas, {} slots",
                           renderer::light_function::kAtlasWidth, renderer::light_function::kAtlasHeight,
                           light_function_atlas.slot_count());
        }
    }

    const std::vector<u8> orb_vertex_code = read_binary_file(paths_.shaders / "lux_orb.vert.spv");
    const std::vector<u8> orb_fragment_code = read_binary_file(paths_.shaders / "lux_orb.frag.spv");
    if (orb_vertex_code.empty() || orb_fragment_code.empty()) {
        WHALE_LOG_ERROR("app", "failed to read the Lux orb shaders");
        return LuxCreateResult::Failed;
    }
    const rhi::DescriptorBinding orb_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
    };
    orb_layout_ = device_.create_descriptor_set_layout(orb_bindings);
    if (!orb_layout_) {
        WHALE_LOG_ERROR("app", "failed to create the Lux orb descriptor layout");
        return LuxCreateResult::Failed;
    }

    const rhi::VertexAttribute orb_attributes[] = {
        {0, static_cast<u32>(offsetof(renderer::MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(renderer::MeshVertex, normal)), rhi::VertexFormat::Float3},
    };
    const rhi::DescriptorSetLayout* orb_layouts[] = {orb_layout_.get()};
    rhi::PipelineDesc orb_desc;
    orb_desc.vertex_spirv = orb_vertex_code;
    orb_desc.fragment_spirv = orb_fragment_code;
    orb_desc.attributes = orb_attributes;
    orb_desc.descriptor_layouts = orb_layouts;
    orb_desc.vertex_stride = sizeof(renderer::MeshVertex);
    orb_desc.depth_test = true;
    orb_desc.depth_write = false;
    orb_desc.cull_back_faces = false;
    orb_desc.use_swapchain_format = false;
    orb_desc.color_format = rhi::TextureFormat::Rgba16Float;
    orb_desc.depth_attachment = true;
    orb_desc.front_face_clockwise = true;
    orb_desc.additive_blend = true;
    orb_pipeline = device_.create_pipeline(orb_desc);
    if (!orb_pipeline) {
        WHALE_LOG_ERROR("app", "failed to create the Lux orb pipeline");
        return LuxCreateResult::Failed;
    }

    orb_capacity = inputs.options.lux_count + 2u;
    const u64 orb_bytes = static_cast<u64>(orb_capacity) * sizeof(OrbInstance);
    for (u32 slot = 0; slot < device_.frames_in_flight(); ++slot) {
        orb_buffers[slot] = device_.create_buffer(nullptr, orb_bytes, rhi::BufferUsage::Storage);
        orb_staging[slot] = device_.create_buffer(nullptr, orb_bytes, rhi::BufferUsage::Staging);
        orb_sets[slot] = device_.create_descriptor_set(*orb_layout_);
        if (!orb_buffers[slot] || !orb_staging[slot] || !orb_sets[slot]) {
            WHALE_LOG_ERROR("app", "failed to allocate the Lux orb buffers");
            return LuxCreateResult::Failed;
        }
        orb_sets[slot]->write_uniform_buffer(0, *inputs.camera_buffers[slot], inputs.camera_uniform_bytes);
        orb_sets[slot]->write_storage_buffer(1, *orb_buffers[slot]);
    }
    return LuxCreateResult::Ok;
}

void LuxLightField::seed(const Options& options, u32 lights_per_pixel, u32 draw_item_count) {
    emissive_proxy_budget = emissive_config.max_proxies == 0u
                                ? draw_item_count
                                : std::min(draw_item_count, emissive_config.max_proxies);
    const Vec3 palette[] = {
        {1.00f, 0.32f, 0.16f}, {0.22f, 0.52f, 1.00f}, {0.20f, 1.00f, 0.55f},
        {1.00f, 0.82f, 0.22f}, {0.82f, 0.28f, 1.00f}, {0.20f, 1.00f, 0.96f},
    };
    u32 state = 0x51ED2701u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) / 16777216.0f;
    };
    light_seeds_.reserve(options.lux_count + 2u);
    for (u32 index = 0; index < options.lux_count; ++index) {
        LuxLightSeed seed;
        seed.base = {next() * 28.0f - 14.0f, 0.45f + next() * 5.8f, next() * 26.0f - 13.0f};
        seed.color = palette[index % 6u];
        seed.color = seed.color * (0.75f + 0.25f * next());
        seed.phase = next() * 6.28318530718f;
        seed.radius = 0.075f + next() * 0.05f;
        seed.intensity = 1.0f + next() * 1.6f;
        seed.range = 2.2f + next() * 2.4f;
        seed.type = (index % 8u) == 0u ? 1u : 0u;
        seed.light_function = seed.type == 1u ? 1u : ((index % 16u) == 0u ? 2u : 0u);
        seed.direction = normalize(Vec3{next() - 0.5f, -1.0f, next() - 0.5f});
        light_seeds_.push_back(seed);
    }
    LuxLightSeed warm;
    warm.base = {-4.2f, 2.6f, 2.4f};
    warm.color = {1.0f, 0.61f, 0.29f};
    warm.phase = 0.0f;
    warm.radius = 0.16f;
    warm.intensity = 4.0f;
    warm.range = 11.0f;
    light_seeds_.push_back(warm);
    LuxLightSeed cool;
    cool.base = {4.4f, 2.2f, -2.2f};
    cool.color = {0.21f, 0.43f, 1.0f};
    cool.phase = 1.7f;
    cool.radius = 0.16f;
    cool.intensity = 4.0f;
    cool.range = 11.0f;
    light_seeds_.push_back(cool);
    lights.reserve(light_seeds_.size());
    orbs.reserve(light_seeds_.size());
    WHALE_LOG_INFO("app", "Lux: {} demo lights, budget {} per pixel", light_seeds_.size() - 2u,
                   lights_per_pixel);
}

void LuxLightField::update(f32 time) {
    lights.clear();
    orbs.clear();
    for (const LuxLightSeed& seed : light_seeds_) {
        renderer::lux::Light light;
        light.position = seed.base + Vec3{std::sin(time * 0.45f + seed.phase) * 0.65f,
                                          std::sin(time * 0.80f + seed.phase * 1.7f) * 0.16f,
                                          std::cos(time * 0.38f + seed.phase * 0.6f) * 0.65f};
        light.direction = seed.direction;
        light.color = seed.color;
        light.intensity = seed.intensity * (0.88f + 0.12f * std::sin(time * 1.3f + seed.phase));
        light.range = seed.range;
        light.type = seed.type == 1u ? static_cast<u32>(renderer::lux::LightType::Spot)
                                     : static_cast<u32>(renderer::lux::LightType::Point);
        light.inner_cos = std::cos(0.22f);
        light.outer_cos = std::cos(0.58f);
        light.shadow_mask = 0u;
        light.light_function = seed.light_function;
        light.light_function_fade = 24.0f;
        light.light_function_disabled_brightness = 0.02f;
        lights.push_back(light);

        OrbInstance orb;
        orb.position_radius = Vec4(light.position, seed.radius);
        orb.color_intensity = Vec4(light.color, light.intensity * 0.012f);
        orbs.push_back(orb);
    }
};

// Fills the GPU light list. `shadow_handles` is indexed by lux light index and carries the
// packed local-shadow handle (0 = unshadowed, record + 1 otherwise). The light-function
// records are built in the same canonical order, so a record index equals the light-buffer
// position the R2 index list stores.
void LuxLightField::rebuild_view_lights(const Mat4& view, std::span<const u32> shadow_handles,
                                        rhi::Buffer* light_function_records, u32 slot,
                                        std::span<const DrawItem> draw_items,
                                        const std::unordered_map<const renderer::Material*, Vec3>& emissive,
                                        const Vec3& camera_position) {
    view_lights.clear();
    view_lights.reserve(lights.size());
    std::vector<renderer::light_function::Record> records;
    records.reserve(lights.size());
    // Upload the light buffer in stable content-key order. The R2 culler writes indices in
    // ascending buffer order, so this makes the GPU cluster list canonical: a permuted caller
    // array produces the same sample stream and the same image.
    const std::vector<u32> upload_order = renderer::lux::canonical_light_order(lights);
    for (const u32 index : upload_order) {
        const renderer::lux::Light& light = lights[index];
        const u32 handle = index < shadow_handles.size() ? shadow_handles[index] : 0u;
        const Vec4 world = view * Vec4(light.position, 1.0f);
        const Vec3 view_position{world.x, world.y, world.z};
        const bool spot = light.type == static_cast<u32>(renderer::lux::LightType::Spot);
        if (spot) {
            const Vec4 direction = view * Vec4(light.direction, 0.0f);
            view_lights.push_back(renderer::cluster::make_spot_light(
                view_position, Vec3{direction.x, direction.y, direction.z}, light.range,
                std::acos(std::clamp(light.inner_cos, -1.0f, 1.0f)),
                std::acos(std::clamp(light.outer_cos, -1.0f, 1.0f)), light.color, light.intensity, handle,
                light.ies_profile));
        } else {
            view_lights.push_back(renderer::cluster::make_point_light(
                view_position, light.range, light.color, light.intensity, handle, light.ies_profile));
        }

        renderer::light_function::Desc desc;
        desc.atlas_slot = light.light_function;
        desc.fade_distance = light.light_function_fade;
        desc.disabled_brightness = light.light_function_disabled_brightness;
        desc.light_position = light.position;
        desc.travel_axis = spot ? light.direction : Vec3{0.0f, -1.0f, 0.0f};
        desc.spot = spot;
        desc.outer_cone_radians = spot ? std::acos(std::clamp(light.outer_cos, -1.0f, 1.0f)) : 0.0f;
        records.push_back(renderer::light_function::make_record(desc));
    }

    if (light_function_records && !records.empty()) {
        const u64 bytes = static_cast<u64>(records.size()) * sizeof(renderer::light_function::Record);
        if (!light_function_records->write(records.data(), bytes)) {
            WHALE_LOG_WARN("app", "light-function records failed to upload for slot {}", slot);
        }
    }

    // Emissive surface proxies. Every draw item that carries emitted radiance becomes a point
    // light through the same cluster path, so a glowing panel lights the room instead of only
    // showing its own glow. The patch area is the item's screen-independent bounds footprint
    // reduced to a single face, and the normal is the direction from the bounds centre to the
    // camera, which is the face the viewer can actually see emit. A zero-emissive scene adds no
    // proxies and the light list is byte-identical to the pre-D2 build.
    patches.clear();
    const Vec3 camera_position_for_lux = camera_position;
    for (const DrawItem& item : draw_items) {
        // An item may name its own emitted colour (the glTF path folds the material's emissive
        // strength into it), but a procedurally built material only has it in the uniforms it
        // was created from. The material table covers both paths; the per-item value wins when
        // it is non-zero.
        Vec3 emitted = item.emissive;
        if (emitted.x <= 0.0f && emitted.y <= 0.0f && emitted.z <= 0.0f) {
            if (const auto found = emissive.find(item.material); found != emissive.end()) {
                emitted = found->second;
            }
        }
        renderer::lux::EmissivePatch patch;
        if (!renderer::lux::emissive_patch_from_bounds(item.bounds.min, item.bounds.max, emitted,
                                                       camera_position_for_lux, patch)) {
            continue;
        }
        patches.push_back(patch);
    }
    if (!patches.empty()) {
        std::vector<renderer::cluster::ClusterLight> proxies =
            renderer::lux::build_emissive_proxies(patches, view, emissive_config);
        // The cluster culler rejects a frame whose light list exceeds its capacity, so the
        // append is clamped instead of risking a dark Lux frame. The ranking already ordered the
        // proxies by descending power, so a truncated list keeps the strongest emitters.
        if (proxies.size() > emissive_proxy_budget) {
            proxies.resize(emissive_proxy_budget);
        }
        view_lights.insert(view_lights.end(), proxies.begin(), proxies.end());
        // Reported once so a capture can tell whether a scene reached the proxy path at all. A
        // scene with no emitter leaves patches empty and never enters this branch.
        if (!proxies_reported) {
            WHALE_LOG_INFO("app", "Lux: {} emissive patch(es) -> {} proxy light(s)", patches.size(),
                           proxies.size());
            proxies_reported = true;
        }
    }
}

void LuxLightField::pack_glint_lights(bool glint_local_lights,
                                      std::vector<renderer::GlintWorldLight>& out) const {
    if (glint_local_lights) {
        out.clear();
        for (const renderer::lux::Light& light : lights) {
            renderer::GlintWorldLight packed;
            packed.position = light.position;
            packed.color = light.color;
            packed.direction = light.direction;
            packed.range = light.range;
            packed.intensity = light.intensity;
            packed.inner_cos = light.inner_cos;
            packed.outer_cos = light.outer_cos;
            packed.spot = light.type == static_cast<u32>(renderer::lux::LightType::Spot);
            out.push_back(packed);
        }
        if (!patches.empty()) {
            // World-space proxies: identity view leaves the emissive proxy builder working in
            // world space, which is what the surface cache needs.
            const std::vector<renderer::cluster::ClusterLight> world_proxies =
                renderer::lux::build_emissive_proxies(patches, Mat4::identity(), emissive_config);
            for (const renderer::cluster::ClusterLight& light : world_proxies) {
                renderer::GlintWorldLight packed;
                packed.position =
                    Vec3{light.position_range.x, light.position_range.y, light.position_range.z};
                packed.range = light.position_range.w;
                packed.color =
                    Vec3{light.color_intensity.x, light.color_intensity.y, light.color_intensity.z};
                packed.intensity = light.color_intensity.w;
                packed.direction =
                    Vec3{light.direction_kind.x, light.direction_kind.y, light.direction_kind.z};
                packed.spot = light.direction_kind.w > 0.5f;
                packed.inner_cos = light.spot.x;
                packed.outer_cos = light.spot.y;
                out.push_back(packed);
            }
        }
    }
}

void LuxLane::destroy() {
    for (auto& set : orb_sets) {
        set.reset();
    }
    for (auto& buffer : orb_buffers) {
        buffer.reset();
    }
    for (auto& buffer : orb_staging) {
        buffer.reset();
    }
    orb_pipeline.reset();
    orb_layout_.reset();
    light_function_atlas_texture.reset();
    pass.destroy();
}

bool LuxLane::ensure_runtime(u32 width, u32 height, f32 near_plane, f32 far_plane,
                             const Mat4& cluster_projection, u32 max_lights) {
    const bool size_changed = !ready || grid.render_width != width || grid.render_height != height;
    if (!size_changed) {
        return true;
    }
    const std::vector<u8> assign_spirv = read_binary_file(paths_.shaders / "cluster_light_assign.comp.spv");
    if (assign_spirv.empty()) {
        WHALE_LOG_ERROR("app", "failed to read the cluster light assignment shader");
        return false;
    }

    grid = renderer::cluster::ClusterGridDesc{};
    grid.render_width = width;
    grid.render_height = height;
    grid.near_plane = near_plane;
    grid.max_distance = std::min(120.0f, far_plane * 0.75f);
    grid.last_slice_far_distance = far_plane;
    mapping = renderer::cluster::make_slice_mapping(grid.near_plane, grid.max_distance, grid.slices);

    renderer::cluster::ClusterCullerDesc culler_desc;
    culler_desc.grid = grid;
    culler_desc.compute_spirv = assign_spirv;
    culler_desc.max_lights = max_lights;
    culler_desc.max_lights_per_cluster = renderer::cluster::kMaxLightsPerCluster;
    for (u32 slot = 0; slot < device_.frames_in_flight(); ++slot) {
        cullers[slot] = std::make_unique<renderer::cluster::ClusterCuller>(device_, culler_desc);
        if (!cullers[slot]->valid()) {
            WHALE_LOG_WARN("app", "failed to create the Lux cluster culler for slot {}", slot);
            cullers[slot].reset();
            ready = false;
            return false;
        }
    }

    aabbs.resize(grid.cluster_count());
    renderer::cluster::build_cluster_aabbs(grid, cluster_projection, aabbs);
    for (bool& valid : history_valid) {
        valid = false;
    }
    pass.reset_history();
    ready = true;
    WHALE_LOG_INFO("app", "Lux cluster grid: {} clusters at {}x{}, slices {}..{} m", grid.cluster_count(),
                   grid.render_width, grid.render_height, grid.near_plane, grid.max_distance);
    return true;
}

LuxShadowScheduler::LuxShadowScheduler(const renderer::lux::LocalShadowConfig& config,
                                       renderer::lux::LocalShadowAtlas& atlas)
    : config_(config), atlas_(atlas) {}

bool LuxShadowScheduler::create_slot_buffers(rhi::Device& device, u32 slot) {
    if (slot >= slot_buffers_.size()) {
        return false;
    }
    SlotBuffers& target = slot_buffers_[slot];
    target.uniforms =
        device.create_buffer(nullptr, sizeof(renderer::lux::LocalShadowUniformsGpu),
                             rhi::BufferUsage::Uniform);
    target.pages = device.create_buffer(nullptr,
                                        sizeof(renderer::lux::LocalShadowPageGpu) * config_.page_pool,
                                        rhi::BufferUsage::StorageDynamic);
    target.lights =
        device.create_buffer(nullptr, sizeof(renderer::lux::LocalShadowLightGpu) * config_.max_lights,
                             rhi::BufferUsage::StorageDynamic);
    return target.uniforms != nullptr && target.pages != nullptr && target.lights != nullptr;
}

LuxShadowFrameBuffers LuxShadowScheduler::buffers(u32 slot) const {
    if (slot >= slot_buffers_.size()) {
        return {};
    }
    const SlotBuffers& source = slot_buffers_[slot];
    return {source.uniforms.get(), source.pages.get(), source.lights.get()};
}

void LuxShadowScheduler::destroy() {
    for (SlotBuffers& slot : slot_buffers_) {
        slot.lights.reset();
        slot.pages.reset();
        slot.uniforms.reset();
    }
}

void LuxShadowScheduler::update(std::span<const renderer::lux::Light> lights, const Vec3& eye,
                                bool shadows_active, bool shadow_debug, u32 slot, u64 frame_index) {
    const LuxShadowFrameBuffers buffers = this->buffers(slot);
    shadow_handles.assign(lights.size(), 0u);
    if (!shadows_active) {
        return;
    }
    struct ShadowCandidate {
        u32 index = 0;
        f32 priority = 0.0f;
    };
    std::vector<ShadowCandidate> candidates;
    candidates.reserve(lights.size());
    for (u32 index = 0; index < lights.size(); ++index) {
        const renderer::lux::Light& light = lights[index];
        const f32 distance_squared = length_squared(light.position - eye);
        const f32 priority = light.intensity * light.range / (1.0f + distance_squared);
        candidates.push_back({index, priority});
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const ShadowCandidate& a, const ShadowCandidate& b) {
                  if (a.priority != b.priority) {
                      return a.priority > b.priority;
                  }
                  return a.index < b.index;
              });

    std::vector<renderer::lux::LocalShadowRequest> requests;
    std::vector<u32> chosen;
    u32 pages_reserved = 0;
    const auto try_add = [&](u32 index) {
        if (chosen.size() >= config_.max_lights ||
            std::find(chosen.begin(), chosen.end(), index) != chosen.end()) {
            return;
        }
        const renderer::lux::Light& light = lights[index];
        const bool spot = light.type == static_cast<u32>(renderer::lux::LightType::Spot);
        const u32 faces = spot ? 1u : renderer::lux::kLocalShadowFacesPerPoint;
        if (pages_reserved + faces > config_.page_pool) {
            return;
        }
        pages_reserved += faces;
        chosen.push_back(index);
    };
    // The two static courtyard lights are the capture's key lights; always give them pages
    // before the animated field competes for the remaining budget.
    if (lights.size() >= 2u) {
        try_add(static_cast<u32>(lights.size() - 2u));
        try_add(static_cast<u32>(lights.size() - 1u));
    }
    for (const ShadowCandidate& candidate : candidates) {
        try_add(candidate.index);
        if (chosen.size() >= config_.max_lights) {
            break;
        }
    }
    std::sort(chosen.begin(), chosen.end());
    requests.reserve(chosen.size());
    for (const u32 index : chosen) {
        const renderer::lux::Light& light = lights[index];
        renderer::lux::LocalShadowRequest request;
        request.light_index = index;
        request.position = light.position;
        request.direction = light.direction;
        request.range = light.range;
        if (light.type == static_cast<u32>(renderer::lux::LightType::Spot)) {
            request.kind = renderer::lux::LocalShadowKind::Spot;
            request.outer_angle = std::acos(std::clamp(light.outer_cos, -1.0f, 1.0f));
        } else {
            request.kind = renderer::lux::LocalShadowKind::Point;
            request.outer_angle = 0.78539816339f;
        }
        requests.push_back(request);
    }

    plan = atlas_.build_frame(requests, frame_index);
    for (usize index = 0; index < requests.size(); ++index) {
        const renderer::lux::LocalShadowAssignment& assignment = plan.assignments[index];
        if (assignment.valid()) {
            shadow_handles[requests[index].light_index] = assignment.record + 1u;
        }
    }
    plan.gpu.params.w = shadow_debug ? 1.0f : 0.0f;
    if (buffers.uniforms || buffers.pages || buffers.lights) {
        bool uploaded = true;
        if (buffers.uniforms) {
            uploaded &= buffers.uniforms->write(&plan.gpu, sizeof(plan.gpu));
        } else {
            uploaded = false;
        }
        if (buffers.pages && !plan.pages.empty()) {
            uploaded &= buffers.pages->write(plan.pages.data(),
                                             plan.pages.size() * sizeof(renderer::lux::LocalShadowPageGpu));
        } else {
            uploaded = false;
        }
        if (buffers.lights && !plan.lights.empty()) {
            uploaded &= buffers.lights->write(plan.lights.data(),
                                              plan.lights.size() *
                                                  sizeof(renderer::lux::LocalShadowLightGpu));
        } else {
            uploaded = false;
        }
        if (!uploaded) {
            WHALE_LOG_WARN("lux-shadow", "local shadow records failed to upload for slot {}", slot);
        }
    }

    const u64 report_interval = 120;
    if (frame_index == 0 || frame_index - reported_frame_ >= report_interval) {
        reported_frame_ = frame_index;
        u32 handle_count = 0;
        for (const u32 handle : shadow_handles) {
            if (handle != 0u) {
                ++handle_count;
            }
        }
        WHALE_LOG_INFO("lux-shadow",
                       "lights {}/{} handles {} pages {}/{} faces {} evictions {} rejected {} "
                       "memory {:.1f} MiB",
                       plan.stats.shadowed_lights, plan.stats.requested_lights, handle_count,
                       plan.stats.pages_used, plan.stats.pool_pages, plan.stats.rendered_faces,
                       plan.stats.evictions,
                       plan.stats.rejected_lights,
                       static_cast<double>(plan.stats.atlas_bytes) / (1024.0 * 1024.0));
    }
}

} // namespace whale::pbr_sample
