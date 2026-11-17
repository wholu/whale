#pragma once

// Shared helpers for the courtyard screen-space readback cases, split out of
// tests/unit/renderer/test_screen_space_courtyard.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The three anonymous-namespace
// helper blocks of the old unit moved here verbatim, with each function definition marked
// `inline`, so every unit that uses them sees exactly one definition and no unit warns
// about an unused helper it does not call.

#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/renderer/ScreenSpace.h"
#include "gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"
#include "test_screen_space_shared.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace whale;
using namespace screen_space_test;

// ---------------------------------------------------------------------------------------------
// Multi-frame GPU readback through a real SsrPass
// ---------------------------------------------------------------------------------------------
//
// These tests drive the cached FrameGraph once per frame with begin_frame()/end_frame() so the
// pass sees a real monotonically increasing Device::frame_index(). That is the only way to observe
// the temporal kRing rotation, the persistent-history handoff and the per-frame Hi-Z gate through
// the production descriptor sets and barriers instead of the standalone shader dispatch.



struct SsrGpuReadback {
    std::unique_ptr<rhi::Buffer> staging;
    std::vector<u16> texels;
    u64 bytes = 0;
};

inline SsrGpuReadback create_ssr_gpu_readback(rhi::Device& device, u32 width, u32 height) {
    SsrGpuReadback readback;
    readback.bytes = static_cast<u64>(width) * height * 4u * sizeof(u16);
    readback.texels.assign(static_cast<usize>(width) * height * 4u, 0u);
    readback.staging = device.create_buffer(nullptr, readback.bytes, rhi::BufferUsage::Staging);
    return readback;
}

// Copies every target out of the device after the frame has retired. `submit_immediate()` waits
// for its queue, so the staging buffers are readable when it returns.
inline bool read_ssr_gpu_textures(
    rhi::Device& device,
    const std::vector<std::pair<const rhi::Texture*, SsrGpuReadback*>>& targets) {
    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        for (const auto& [texture, target] : targets) {
            if (texture == nullptr || target == nullptr || target->staging == nullptr) {
                continue;
            }
            commands.transition(*const_cast<rhi::Texture*>(texture), rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*const_cast<rhi::Texture*>(texture),
                                            *target->staging);
        }
    });
    if (!submitted) {
        return false;
    }
    for (const auto& [texture, target] : targets) {
        if (texture == nullptr || target == nullptr || target->staging == nullptr) {
            continue;
        }
        if (!target->staging->read(target->texels.data(), target->bytes)) {
            return false;
        }
    }
    return true;
}

inline std::unique_ptr<rhi::Texture> make_ssr_gpu_texture(rhi::Device& device, u32 width, u32 height,
                                                   rhi::TextureFormat format,
                                                   rhi::TextureUsage usage, const char* name) {
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = format;
    desc.usage = usage;
    desc.name = name;
    return device.create_texture(desc);
}


// Mirrors ssr_trace.comp's view_position_from_depth() so a test can construct the normal that
// produces a chosen reflection direction.
inline Vec3 test_view_position_from_depth(const Mat4& inverse_projection, const Vec2& uv, f32 depth) {
    const Vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f};
    const Vec4 view = inverse_projection * clip;
    const f32 w = std::max(view.w, 1.0e-6f);
    return {view.x / w, view.y / w, view.z / w};
}

// Normal that makes reflect(normalize(view_position), normal) equal `direction`.
inline Vec3 test_normal_for_reflection(const Vec3& view_position, const Vec3& direction) {
    const Vec3 incident = normalize(view_position);
    const Vec3 reflected = normalize(direction);
    return normalize(reflected - incident);
}

inline Vec3 test_normal_towards(const Vec3& view_position, const Vec3& target) {
    return test_normal_for_reflection(view_position, normalize(target - view_position));
}

inline std::vector<f32> flatten_ssr_hzb(const TestSsrHzb& hzb) {
    std::vector<f32> data(hzb.pyramid.texel_count() * 2u, 0.0f);
    for (u32 level = 0; level < hzb.layout.level_count; ++level) {
        const u32 width = renderer::ssr_hzb_level_extent(hzb.layout.mip0_width, level);
        const u32 height = renderer::ssr_hzb_level_extent(hzb.layout.mip0_height, level);
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const renderer::SsrHzbSample cell = sample_ssr_hzb(hzb.pyramid, level, x, y);
                const usize index =
                    static_cast<usize>(renderer::ssr_hzb_level_offset(hzb.layout, level)) +
                    static_cast<usize>(y) * width + x;
                data[index * 2u + 0u] = cell.min_depth;
                data[index * 2u + 1u] = cell.max_depth;
            }
        }
    }
    return data;
}

inline std::unique_ptr<rhi::Buffer> upload_ssr_hzb(rhi::Device& device, const TestSsrHzb& hzb) {
    const std::vector<f32> data = flatten_ssr_hzb(hzb);
    return device.create_buffer(data.data(), data.size() * sizeof(f32), rhi::BufferUsage::Storage);
}

// A 1x1 cube whose +X face is green. `ssr_trace.comp` samples the miss fallback with an explicit
// LOD; every deliberately rough texel in the resolve parity scene is given a normal that reflects
// exactly along +X, so only the initialized face is ever fetched.
inline std::unique_ptr<rhi::Texture> make_green_fallback_cube(rhi::Device& device) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.is_cubemap = true;
    desc.name = "ssr_resolve_parity_fallback";
    auto cube = device.create_texture(desc);
    if (cube == nullptr) {
        return nullptr;
    }
    // A descriptor with a samplerCube points at all six layers, and validation requires every
    // layer to be in the descriptor's layout even though this test only samples +X. Move the
    // whole image out of UNDEFINED first; upload_texture() then fills layer 0 and leaves the
    // other five in ShaderRead with undefined (but legally laid out) contents.
    if (!device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*cube, rhi::TextureLayout::ShaderRead);
        })) {
        return nullptr;
    }
    const u16 green[4] = {to_half(0.0f), to_half(1.0f), to_half(0.0f), to_half(1.0f)};
    if (!device.upload_texture(*cube, green, sizeof(green))) {
        return nullptr;
    }
    return cube;
}


struct TestPlaneFrame {
    std::vector<f32> depth;
    std::vector<u16> velocity;
};

inline void fill_oriented_plane_frame(u32 width, u32 height, f32 plane_z,
                               const renderer::ScreenSpaceView& view,
                               const renderer::ScreenSpaceView* previous,
                               TestPlaneFrame& out) {
    out.depth.assign(static_cast<usize>(width) * height, 1.0f);
    out.velocity.assign(static_cast<usize>(width) * height * 2u, 0u);
    const Mat4 inverse_projection = view.inverse_projection();
    const Mat4 inverse_view = view.view.inverse();
    const Vec4 eye_h = inverse_view * Vec4{0.0f, 0.0f, 0.0f, 1.0f};
    const Vec3 eye{eye_h.x, eye_h.y, eye_h.z};
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const Vec2 ndc{2.0f * (static_cast<f32>(x) + 0.5f) / static_cast<f32>(width) - 1.0f,
                           1.0f - 2.0f * (static_cast<f32>(y) + 0.5f) / static_cast<f32>(height)};
            const Vec4 view_ray = inverse_projection * Vec4{ndc.x, ndc.y, 1.0f, 1.0f};
            const f32 ray_w = std::max(view_ray.w, 1.0e-6f);
            const Vec3 direction_view =
                normalize(Vec3{view_ray.x / ray_w, view_ray.y / ray_w, view_ray.z / ray_w});
            const Vec4 world_direction_h = inverse_view * Vec4{direction_view, 0.0f};
            const Vec3 world_direction =
                normalize(Vec3{world_direction_h.x, world_direction_h.y, world_direction_h.z});
            const usize index = static_cast<usize>(y) * width + x;
            if (std::fabs(world_direction.z) < 1.0e-7f) {
                continue;
            }
            const f32 t = (plane_z - eye.z) / world_direction.z;
            if (t <= 0.0f) {
                continue;
            }
            const Vec3 world = eye + world_direction * t;
            const Vec4 view_position = view.view * Vec4{world, 1.0f};
            const Vec4 clip = view.projection *
                              Vec4{view_position.x, view_position.y, view_position.z, 1.0f};
            if (std::fabs(clip.w) > 1.0e-6f) {
                out.depth[index] = clamp(clip.z / clip.w, 0.0f, 1.0f);
            }
            if (previous != nullptr) {
                const Vec4 previous_position = previous->view * Vec4{world, 1.0f};
                const Vec2 previous_uv = project_test_uv(
                    *previous, Vec3{previous_position.x, previous_position.y, previous_position.z});
                const Vec2 current_uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(width),
                                      (static_cast<f32>(y) + 0.5f) / static_cast<f32>(height)};
                out.velocity[index * 2u + 0u] = to_half(current_uv.x - previous_uv.x);
                out.velocity[index * 2u + 1u] = to_half(current_uv.y - previous_uv.y);
            }
        }
    }
}


enum class ReadbackOutcome { Ok, Skipped, Failed };

struct ReadbackRun {
    ReadbackOutcome outcome = ReadbackOutcome::Skipped;
    int exit_code = 0;
    std::string log;
};

inline std::filesystem::path resolve_pbr_executable() {
#if !defined(WHALE_PBR_PATH)
    return {};
#else
    const std::filesystem::path configured = test::absolute_path(WHALE_PBR_PATH);
    if (std::filesystem::exists(configured)) {
        return configured;
    }
    const std::filesystem::path cwd = std::filesystem::current_path();
    const std::filesystem::path candidates[] = {
        cwd / "build" / "windows-x64" / "bin" / "whale_pbr.exe",
        cwd / "bin" / "whale_pbr.exe",
        cwd / ".." / "bin" / "whale_pbr.exe",
    };
    for (const std::filesystem::path& candidate : candidates) {
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
    }
    return configured;
#endif
}

inline std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

inline std::filesystem::path make_readback_temp_directory() {
    std::error_code error_code;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path path =
        std::filesystem::temp_directory_path(error_code) /
        ("whale_ssr_courtyard_" + std::to_string(static_cast<long long>(stamp)));
    std::filesystem::create_directories(path, error_code);
    return path;
}

inline ReadbackRun run_pbr_readback(const std::filesystem::path& directory, const std::string& args) {
    ReadbackRun run;
    const std::filesystem::path executable = resolve_pbr_executable();
    if (executable.empty() || !std::filesystem::exists(executable)) {
        return run;
    }
    if (!whale_gpu_test::ensure_gpu_test_lock()) {
        run.outcome = ReadbackOutcome::Skipped;
        run.log = "GPU test lock unavailable";
        return run;
    }
    std::error_code error_code;
    std::filesystem::create_directories(directory, error_code);
    const std::filesystem::path log_path = directory / "sample.log";
    const std::string inner = "\"" + executable.string() + "\" " + args + " > \"" +
                              log_path.string() + "\" 2>&1";
#if defined(_WIN32)
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    run.exit_code = std::system(command.c_str());
    run.log = read_text_file(log_path);
    if (run.exit_code != 0) {
        const bool no_device = run.log.find("failed to create the Vulkan device") !=
                                   std::string::npos ||
                               run.log.find("no Vulkan device") != std::string::npos;
        run.outcome = no_device ? ReadbackOutcome::Skipped : ReadbackOutcome::Failed;
        return run;
    }
    run.outcome = ReadbackOutcome::Ok;
    return run;
}

// Declaration order of the pass nodes in a FrameGraph DOT dump. Every post pass writes a new
// full-resolution target, so its declaration order is also its execution order.
inline std::vector<std::string> graph_pass_names(const std::string& dot) {
    std::vector<std::string> names;
    const std::string label = "[label=\"";
    const std::string suffix = "\\npass ";
    usize position = 0;
    while (true) {
        const usize begin = dot.find(label, position);
        if (begin == std::string::npos) {
            break;
        }
        const usize name_begin = begin + label.size();
        const usize end = dot.find(suffix, name_begin);
        if (end == std::string::npos) {
            // Resource nodes carry a label without the pass suffix.
            position = name_begin;
            continue;
        }
        names.push_back(dot.substr(name_begin, end - name_begin));
        position = end + suffix.size();
    }
    return names;
}

inline std::optional<usize> graph_pass_index(const std::vector<std::string>& names,
                                      std::string_view pass_name) {
    for (usize index = 0; index < names.size(); ++index) {
        if (names[index] == pass_name) {
            return index;
        }
    }
    return std::nullopt;
}

// The graph-order assertion for finding #2: the sample's compiled DOT chain must declare bloom
// before the grading LUT (the static post_pass_order() array alone cannot catch this), and the
// DoF passes must be gone when the speed gate skips them.

struct CourtyardReadback {
    u32 width = 0;
    u32 height = 0;
    u32 half_width = 0;
    u32 half_height = 0;
    bool temporal = false;
    bool frame_reset = false;
    bool has_normals = false;
    bool has_material = false;
    bool normals_encoded = false;
    u64 frame_index = 0;
    u32 history_read_slot = 0;
    u32 history_write_slot = 0;
    Vec2 trace_jitter{};
    bool hzb_present = false;
    u32 hzb_levels = 0;
    u32 hzb_mip0_width = 0;
    u32 hzb_mip0_height = 0;
    bool hzb_half_mip0 = false;
    u32 hzb_slot = 0;
    u32 hzb_slot_count = 0;
    u64 hzb_bytes = 0;
    bool hzb_build_ready = false;
    bool hzb_trace_active = false;
    bool cone_enabled = false;
    renderer::ScreenSpaceView view;
    renderer::SsrSettings settings;
    renderer::SsrHzbLayout hzb_layout;
    std::vector<f32> hzb;
    std::vector<f32> depth;
    std::vector<u16> normals;
    std::vector<u8> material;
    std::vector<u16> velocity;
    std::vector<u16> scene;
    std::vector<u16> trace;
    std::vector<u8> classification;
    std::vector<u16> resolve_input;
    std::vector<u16> history_read;
    std::vector<u16> history_write;
    std::vector<u16> reflection;
};

template <typename T>
inline bool read_binary_vector(const std::filesystem::path& path, usize count, std::vector<T>& out) {
    out.assign(count, T{});
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    const std::streamsize bytes = static_cast<std::streamsize>(count * sizeof(T));
    file.read(reinterpret_cast<char*>(out.data()), bytes);
    return file.gcount() == bytes;
}

inline bool parse_readback_meta(const std::filesystem::path& directory,
                         std::map<std::string, std::string>& values) {
    std::ifstream file(directory / "meta.txt");
    if (!file) {
        return false;
    }
    std::string line;
    while (std::getline(file, line)) {
        const usize separator = line.find(' ');
        if (separator == std::string::npos) {
            continue;
        }
        values[line.substr(0, separator)] = line.substr(separator + 1);
    }
    return !values.empty();
}

inline f32 meta_f32(const std::map<std::string, std::string>& values, const char* key, f32 fallback) {
    const auto found = values.find(key);
    if (found == values.end()) {
        return fallback;
    }
    try {
        return std::stof(found->second);
    } catch (...) {
        return fallback;
    }
}

inline u32 meta_u32(const std::map<std::string, std::string>& values, const char* key, u32 fallback) {
    const auto found = values.find(key);
    if (found == values.end()) {
        return fallback;
    }
    try {
        return static_cast<u32>(std::stoul(found->second));
    } catch (...) {
        return fallback;
    }
}

inline u64 meta_u64(const std::map<std::string, std::string>& values, const char* key, u64 fallback) {
    const auto found = values.find(key);
    if (found == values.end()) {
        return fallback;
    }
    try {
        return static_cast<u64>(std::stoull(found->second));
    } catch (...) {
        return fallback;
    }
}

inline bool meta_bool(const std::map<std::string, std::string>& values, const char* key) {
    return meta_u32(values, key, 0u) != 0u;
}

inline Vec2 meta_vec2(const std::map<std::string, std::string>& values, const char* key, Vec2 fallback) {
    const auto found = values.find(key);
    if (found == values.end()) {
        return fallback;
    }
    std::istringstream stream(found->second);
    Vec2 result = fallback;
    if (!(stream >> result.x >> result.y)) {
        return fallback;
    }
    return result;
}

inline bool parse_matrix(const std::map<std::string, std::string>& values, const char* key,
                  Mat4& matrix) {
    const auto found = values.find(key);
    if (found == values.end()) {
        return false;
    }
    std::istringstream stream(found->second);
    for (u32 index = 0; index < 16; ++index) {
        if (!(stream >> matrix.m[index])) {
            return false;
        }
    }
    return true;
}

inline bool load_courtyard_readback(const std::filesystem::path& directory, CourtyardReadback& out,
                             std::string& error) {
    std::map<std::string, std::string> meta;
    if (!parse_readback_meta(directory, meta)) {
        error = "meta.txt missing or empty";
        return false;
    }
    out.width = meta_u32(meta, "width", 0u);
    out.height = meta_u32(meta, "height", 0u);
    out.half_width = (out.width + 1u) / 2u;
    out.half_height = (out.height + 1u) / 2u;
    if (out.width == 0u || out.height == 0u) {
        error = "meta.txt has no target size";
        return false;
    }
    out.temporal = meta_bool(meta, "temporal");
    out.frame_reset = meta_bool(meta, "frame_reset");
    out.has_normals = meta_bool(meta, "has_normals");
    out.has_material = meta_bool(meta, "has_material");
    out.normals_encoded = meta_bool(meta, "normals_encoded");
    out.frame_index = meta_u32(meta, "frame_index", 0u);
    out.history_read_slot = meta_u32(meta, "history_read_slot", 0u);
    out.history_write_slot = meta_u32(meta, "history_write_slot", 0u);
    out.trace_jitter = meta_vec2(meta, "trace_jitter", Vec2{});
    if (!parse_matrix(meta, "view", out.view.view) ||
        !parse_matrix(meta, "projection", out.view.projection)) {
        error = "view/projection matrix missing";
        return false;
    }
    out.view.near_plane = meta_f32(meta, "near_plane", 0.1f);
    out.view.far_plane = meta_f32(meta, "far_plane", 200.0f);
    out.view.width = out.width;
    out.view.height = out.height;
    out.settings.steps = meta_u32(meta, "steps", 12u);
    out.settings.refine_steps = meta_u32(meta, "refine_steps", 4u);
    out.settings.max_distance = meta_f32(meta, "max_distance", 40.0f);
    out.settings.thickness = meta_f32(meta, "thickness", 0.35f);
    out.settings.max_roughness = meta_f32(meta, "max_roughness", 0.70f);
    out.settings.material_roughness = meta_f32(meta, "material_roughness", 0.22f);
    out.settings.edge_fade = meta_f32(meta, "edge_fade", 0.05f);
    out.settings.distance_fade = meta_f32(meta, "distance_fade", 0.20f);
    out.settings.intensity = meta_f32(meta, "intensity", 0.65f);
    out.settings.resolve_depth_threshold = meta_f32(meta, "resolve_depth_threshold", 0.20f);
    out.settings.hiz_enabled = meta_bool(meta, "hiz_enabled");
    out.settings.hiz_start_level = meta_u32(meta, "hiz_start_level", 3u);
    out.settings.hiz_max_cells = meta_u32(meta, "hiz_max_cells", renderer::kSsrHzbMaxCells);
    out.cone_enabled = meta_bool(meta, "cone_enabled");
    out.settings.cone_enabled = out.cone_enabled;
    out.settings.cone_planar_depth_range =
        meta_f32(meta, "cone_planar_depth_range", out.settings.cone_planar_depth_range);
    out.settings.cone_planar_normal_coherence =
        meta_f32(meta, "cone_planar_normal_coherence",
                 out.settings.cone_planar_normal_coherence);
    out.settings.cone_planar_max_velocity =
        meta_f32(meta, "cone_planar_max_velocity", out.settings.cone_planar_max_velocity);
    out.settings.cone_sky_fraction =
        meta_f32(meta, "cone_sky_fraction", out.settings.cone_sky_fraction);
    out.settings.cone_planar_step_scale =
        meta_f32(meta, "cone_planar_step_scale", out.settings.cone_planar_step_scale);
    out.settings.cone_base_radius = meta_f32(meta, "cone_base_radius", out.settings.cone_base_radius);
    out.settings.cone_roughness_radius =
        meta_f32(meta, "cone_roughness_radius", out.settings.cone_roughness_radius);
    out.settings.cone_distance_radius =
        meta_f32(meta, "cone_distance_radius", out.settings.cone_distance_radius);
    out.settings.cone_thickness_scale =
        meta_f32(meta, "cone_thickness_scale", out.settings.cone_thickness_scale);
    out.settings.temporal.enabled = out.temporal;
    out.settings.temporal.history_alpha = meta_f32(meta, "temporal_history_alpha", 0.88f);
    out.settings.temporal.roughness_boost = meta_f32(meta, "temporal_roughness_boost", 0.08f);
    out.settings.temporal.clamp_scale = meta_f32(meta, "temporal_clamp_scale", 1.0f);
    out.settings.temporal.depth_rejection = meta_f32(meta, "temporal_depth_rejection", 0.08f);
    out.settings.temporal.normal_rejection = meta_f32(meta, "temporal_normal_rejection", 0.90f);
    out.settings.temporal.roughness_rejection =
        meta_f32(meta, "temporal_roughness_rejection", 0.12f);
    out.settings.temporal.max_velocity = meta_f32(meta, "temporal_max_velocity", 0.25f);
    out.settings.temporal.max_roughness = out.settings.max_roughness;

    const u64 full_pixels = static_cast<u64>(out.width) * out.height;
    const u64 half_pixels = static_cast<u64>(out.half_width) * out.half_height;
    if (!read_binary_vector(directory / "depth.f32", static_cast<usize>(full_pixels), out.depth) ||
        !read_binary_vector(directory / "normal.rgba16f", static_cast<usize>(full_pixels * 4u),
                            out.normals) ||
        !read_binary_vector(directory / "material.rgba8", static_cast<usize>(full_pixels * 4u),
                            out.material) ||
        !read_binary_vector(directory / "velocity.rg16f", static_cast<usize>(full_pixels * 2u),
                            out.velocity) ||
        !read_binary_vector(directory / "scene.rgba16f", static_cast<usize>(full_pixels * 4u),
                            out.scene) ||
        !read_binary_vector(directory / "trace.rgba16f", static_cast<usize>(half_pixels * 4u),
                            out.trace) ||
        !read_binary_vector(directory / "resolve_input.rgba16f",
                            static_cast<usize>(half_pixels * 4u), out.resolve_input) ||
        !read_binary_vector(directory / "reflection.rgba16f",
                            static_cast<usize>(full_pixels * 4u), out.reflection)) {
        error = "one or more SSR readback files are missing or truncated";
        return false;
    }
    if (out.temporal &&
        (!read_binary_vector(directory / "history_read.rgba16f",
                             static_cast<usize>(half_pixels * 4u), out.history_read) ||
         !read_binary_vector(directory / "history_write.rgba16f",
                             static_cast<usize>(half_pixels * 4u), out.history_write))) {
        error = "temporal history files are missing or truncated";
        return false;
    }
    if (out.cone_enabled &&
        !read_binary_vector(directory / "class.rgba8", static_cast<usize>(half_pixels * 4u),
                            out.classification)) {
        error = "cone classification file is missing or truncated";
        return false;
    }
    out.hzb_present = meta_bool(meta, "hzb_present");
    if (out.hzb_present) {
        out.hzb_levels = meta_u32(meta, "hzb_levels", 0u);
        out.hzb_mip0_width = meta_u32(meta, "hzb_mip0_width", 0u);
        out.hzb_mip0_height = meta_u32(meta, "hzb_mip0_height", 0u);
        out.hzb_half_mip0 = meta_bool(meta, "hzb_half_mip0");
        out.hzb_slot = meta_u32(meta, "hzb_slot", 0u);
        out.hzb_slot_count = meta_u32(meta, "hzb_slot_count", 0u);
        out.hzb_bytes = meta_u64(meta, "hzb_bytes", 0u);
        out.hzb_build_ready = meta_bool(meta, "hzb_build_ready");
        out.hzb_trace_active = meta_bool(meta, "hzb_trace_active");
        out.hzb_layout.level_count = out.hzb_levels;
        out.hzb_layout.mip0_width = out.hzb_mip0_width;
        out.hzb_layout.mip0_height = out.hzb_mip0_height;
        out.hzb_layout.half_mip0 = out.hzb_half_mip0;
        const u32 expected_mip0_width =
            out.hzb_half_mip0 ? (out.width + 1u) / 2u : out.width;
        const u32 expected_mip0_height =
            out.hzb_half_mip0 ? (out.height + 1u) / 2u : out.height;
        if (out.hzb_mip0_width != expected_mip0_width ||
            out.hzb_mip0_height != expected_mip0_height ||
            out.hzb_levels !=
                renderer::strata::strata_hzb_level_count(out.hzb_mip0_width,
                                                         out.hzb_mip0_height)) {
            error = "hzb layout does not match the recorded depth extent";
            return false;
        }
        if (out.hzb_slot_count == 0u || out.hzb_slot >= out.hzb_slot_count ||
            out.hzb_slot != out.frame_index % out.hzb_slot_count) {
            error = "hzb slot does not match the recorded frame index";
            return false;
        }
        const u64 expected_texels =
            renderer::ssr_hzb_level_offset(out.hzb_layout, out.hzb_levels);
        if (out.hzb_bytes != expected_texels * 2u * sizeof(f32) ||
            !read_binary_vector(directory / "hzb.rg32f",
                                static_cast<usize>(expected_texels * 2u), out.hzb)) {
            error = "hzb.rg32f is missing, truncated or does not match the layout";
            return false;
        }
    }
    return true;
}

// Multi-frame readback written by --ssr-readback-frames N. Every entry is a complete single-frame
// directory, so all of the single-frame keys and CPU oracles apply unchanged.
struct CourtyardMultiFrame {
    std::vector<CourtyardReadback> frames;
    std::vector<u64> frame_indices;
};

inline bool load_courtyard_multiframe(const std::filesystem::path& directory, CourtyardMultiFrame& out,
                               std::string& error) {
    std::ifstream file(directory / "multiframe.txt");
    if (!file) {
        error = "multiframe.txt missing";
        return false;
    }
    struct Entry {
        std::string directory;
        u64 frame_index = 0;
    };
    std::vector<Entry> entries;
    u32 declared_count = 0;
    u32 version = 0;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream stream(line);
        std::string key;
        stream >> key;
        if (key == "version") {
            stream >> version;
        } else if (key == "count") {
            stream >> declared_count;
        } else if (key == "entry") {
            u32 ordinal = 0;
            Entry entry;
            if (!(stream >> ordinal >> entry.directory >> entry.frame_index) || ordinal != entries.size()) {
                error = "multiframe.txt entry is malformed or out of order";
                return false;
            }
            entries.push_back(std::move(entry));
        }
    }
    if (version != 1u) {
        error = "multiframe.txt has an unsupported version";
        return false;
    }
    if (declared_count == 0u || entries.size() != declared_count) {
        error = "multiframe.txt count does not match its entries";
        return false;
    }
    out.frames.clear();
    out.frame_indices.clear();
    out.frames.reserve(entries.size());
    out.frame_indices.reserve(entries.size());
    for (const Entry& entry : entries) {
        CourtyardReadback frame;
        std::string frame_error;
        if (!load_courtyard_readback(directory / entry.directory, frame, frame_error)) {
            error = entry.directory + ": " + frame_error;
            return false;
        }
        if (frame.frame_index != entry.frame_index) {
            error = entry.directory + ": meta frame_index does not match the index entry";
            return false;
        }
        out.frame_indices.push_back(entry.frame_index);
        out.frames.push_back(std::move(frame));
    }
    return true;
}

inline Vec3 readback_color(const std::vector<u16>& texels, usize pixel) {
    return {from_half(texels[pixel * 4u + 0u]), from_half(texels[pixel * 4u + 1u]),
            from_half(texels[pixel * 4u + 2u])};
}

inline f32 readback_confidence(const std::vector<u16>& texels, usize pixel) {
    return from_half(texels[pixel * 4u + 3u]);
}

inline Vec3 sample_scene_bilinear(const std::vector<u16>& scene, u32 width, u32 height, const Vec2& uv) {
    const f32 x = uv.x * static_cast<f32>(width) - 0.5f;
    const f32 y = uv.y * static_cast<f32>(height) - 0.5f;
    const i32 x0 = static_cast<i32>(std::floor(x));
    const i32 y0 = static_cast<i32>(std::floor(y));
    const f32 tx = x - static_cast<f32>(x0);
    const f32 ty = y - static_cast<f32>(y0);
    const auto clamp_x = [width](i32 value) {
        return static_cast<u32>(std::clamp(value, 0, static_cast<i32>(width) - 1));
    };
    const auto clamp_y = [height](i32 value) {
        return static_cast<u32>(std::clamp(value, 0, static_cast<i32>(height) - 1));
    };
    const auto fetch = [&](i32 px, i32 py) {
        return readback_color(scene, static_cast<usize>(clamp_y(py)) * width + clamp_x(px));
    };
    const Vec3 top = fetch(x0, y0) * (1.0f - tx) + fetch(x0 + 1, y0) * tx;
    const Vec3 bottom = fetch(x0, y0 + 1) * (1.0f - tx) + fetch(x0 + 1, y0 + 1) * tx;
    return top * (1.0f - ty) + bottom * ty;
}

inline Vec3 readback_world_normal(const CourtyardReadback& readback, u32 x, u32 y) {
    if (!readback.has_normals) {
        return {0.0f, 0.0f, 1.0f};
    }
    const usize pixel = static_cast<usize>(y) * readback.width + x;
    Vec3 normal{from_half(readback.normals[pixel * 4u + 0u]),
                from_half(readback.normals[pixel * 4u + 1u]),
                from_half(readback.normals[pixel * 4u + 2u])};
    if (readback.normals_encoded) {
        normal = normal * 2.0f - Vec3{1.0f, 1.0f, 1.0f};
    }
    const f32 squared = dot(normal, normal);
    if (!(squared > 1.0e-12f) || !std::isfinite(squared)) {
        return {};
    }
    return normal / std::sqrt(squared);
}

inline f32 readback_roughness(const CourtyardReadback& readback, u32 x, u32 y) {
    if (!readback.has_material) {
        return readback.settings.material_roughness;
    }
    const usize pixel = static_cast<usize>(y) * readback.width + x;
    return static_cast<f32>(readback.material[pixel * 4u]) / 255.0f;
}

// Replay trace_ssr_ray()/trace_ssr_ray_hiz() over one recorded courtyard frame and compare the CPU
// result with the GPU half-resolution trace. `use_hiz` selects the oracle; the GPU trace is always
// the recorded target, so calling this twice with the same readback bounds the Hi-Z-vs-linear path
// difference on the same GPU bytes.
struct CourtyardTraceComparison {
    u32 compared = 0;
    u32 expected_hits = 0;
    u32 gpu_hits = 0;
    u32 hit_mismatches = 0;
    f32 maximum_confidence_error = 0.0f;
    f32 maximum_confidence_error_agreed = 0.0f;
    f32 maximum_color_error = 0.0f;
    u32 color_errors_over_5m3 = 0;
    u32 confidence_errors_over_2m3_agreed = 0;
    u32 mismatch_x = 0;
    u32 mismatch_y = 0;
    f32 mismatch_gpu_confidence = 0.0f;
    f32 mismatch_expected_confidence = 0.0f;
    u32 worst_color_x = 0;
    u32 worst_color_y = 0;
    Vec2 worst_expected_uv{};
    Vec3 worst_expected_color{};
    Vec3 worst_gpu_color{};
};

inline CourtyardTraceComparison compare_courtyard_trace(
    const CourtyardReadback& readback, bool use_hiz,
    const std::vector<f32>* hzb_override = nullptr,
    const renderer::SsrHzbLayout* layout_override = nullptr, Vec2 jitter = Vec2{},
    std::vector<f32>* expected_confidence_out = nullptr) {
    CourtyardTraceComparison result;
    if (expected_confidence_out != nullptr) {
        expected_confidence_out->clear();
        expected_confidence_out->reserve(
            static_cast<usize>(readback.half_width) * readback.half_height);
    }
    const Mat4 inverse_projection = readback.view.inverse_projection();
    const std::vector<f32>& hzb = hzb_override != nullptr ? *hzb_override : readback.hzb;
    const renderer::SsrHzbLayout layout =
        layout_override != nullptr ? *layout_override : readback.hzb_layout;
    const auto sample_depth = [&readback](const Vec2& uv) -> f32 {
        const i32 x = std::clamp(static_cast<i32>(uv.x * static_cast<f32>(readback.width)), 0,
                                 static_cast<i32>(readback.width) - 1);
        const i32 y = std::clamp(static_cast<i32>(uv.y * static_cast<f32>(readback.height)), 0,
                                 static_cast<i32>(readback.height) - 1);
        return readback.depth[static_cast<usize>(y) * readback.width + static_cast<u32>(x)];
    };
    const auto sample_hzb = [&hzb, &layout](u32 level, u32 x, u32 y) {
        const u32 level_width = renderer::ssr_hzb_level_extent(layout.mip0_width, level);
        const usize index =
            static_cast<usize>(renderer::ssr_hzb_level_offset(layout, level)) +
            static_cast<usize>(y) * level_width + x;
        if ((index * 2u + 1u) >= hzb.size()) {
            return renderer::SsrHzbSample{};
        }
        return renderer::SsrHzbSample{hzb[index * 2u], hzb[index * 2u + 1u]};
    };

    for (u32 y = 0; y < readback.half_height; ++y) {
        for (u32 x = 0; x < readback.half_width; ++x) {
            const u32 full_x = std::min(x * 2u + 1u, readback.width - 1u);
            const u32 full_y = std::min(y * 2u + 1u, readback.height - 1u);
            // ssr_trace.comp sample UV: (full_pixel + 0.5 + 2 * params4.xy) / size. A zero jitter
            // reproduces the pre-temporal centre tap; with accumulation on, params4 holds the R2
            // offset the recorded frame actually used.
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f + 2.0f * jitter.x) /
                              static_cast<f32>(readback.width),
                          (static_cast<f32>(full_y) + 0.5f + 2.0f * jitter.y) /
                              static_cast<f32>(readback.height)};
            const u32 sample_x = static_cast<u32>(std::clamp(
                static_cast<i32>(uv.x * static_cast<f32>(readback.width)), 0,
                static_cast<i32>(readback.width) - 1));
            const u32 sample_y = static_cast<u32>(std::clamp(
                static_cast<i32>(uv.y * static_cast<f32>(readback.height)), 0,
                static_cast<i32>(readback.height) - 1));
            const usize pixel = static_cast<usize>(y) * readback.half_width + x;
            const f32 gpu_confidence = readback_confidence(readback.trace, pixel);
            const f32 surface_depth =
                readback.depth[static_cast<usize>(sample_y) * readback.width + sample_x];
            const f32 roughness = readback_roughness(readback, sample_x, sample_y);
            bool expected_hit = false;
            f32 expected_confidence = 0.0f;
            Vec2 expected_uv{};
            if (surface_depth < renderer::kSsrSkyDepth &&
                roughness < readback.settings.max_roughness) {
                const Vec3 world_normal = readback_world_normal(readback, sample_x, sample_y);
                const Vec3 view_normal =
                    normalize(readback.view.view.transform_direction(world_normal));
                if (dot(view_normal, view_normal) > 1.0e-8f) {
                    const Vec3 position =
                        test_view_position_from_depth(inverse_projection, uv, surface_depth);
                    const Vec3 view_direction =
                        dot(position, position) > 1.0e-12f
                            ? normalize(position)
                            : Vec3{0.0f, 0.0f, -1.0f};
                    Vec3 reflection =
                        view_direction - view_normal * (2.0f * dot(view_direction, view_normal));
                    if (dot(reflection, view_normal) < 0.0f) {
                        reflection =
                            reflection - view_normal * (2.0f * dot(reflection, view_normal));
                    }
                    const Vec3 origin =
                        position + view_normal * (readback.settings.thickness * 0.5f + 0.005f);
                    renderer::SsrSettings per_pixel = readback.settings;
                    per_pixel.material_roughness = roughness;
                    const renderer::SsrRayHit hit =
                        use_hiz ? renderer::trace_ssr_ray_hiz(readback.view, per_pixel, layout,
                                                              origin, reflection, sample_depth,
                                                              sample_hzb)
                                : renderer::trace_ssr_ray(readback.view, per_pixel, origin,
                                                          reflection, sample_depth);
                    expected_hit = hit.hit;
                    expected_confidence = hit.hit ? hit.confidence : 0.0f;
                    expected_uv = hit.uv;
                }
            }
            const bool gpu_hit = gpu_confidence > 0.0f;
            if (expected_hit != gpu_hit) {
                ++result.hit_mismatches;
                result.mismatch_x = x;
                result.mismatch_y = y;
                result.mismatch_gpu_confidence = gpu_confidence;
                result.mismatch_expected_confidence = expected_confidence;
            }
            const f32 confidence_error = std::fabs(gpu_confidence - expected_confidence);
            result.maximum_confidence_error =
                std::max(result.maximum_confidence_error, confidence_error);
            if (expected_hit == gpu_hit) {
                result.maximum_confidence_error_agreed =
                    std::max(result.maximum_confidence_error_agreed, confidence_error);
                if (confidence_error > 2.0e-3f) {
                    ++result.confidence_errors_over_2m3_agreed;
                }
            }
            if (expected_hit && gpu_hit) {
                ++result.expected_hits;
                const Vec3 expected_color = sample_scene_bilinear(
                    readback.scene, readback.width, readback.height, expected_uv);
                const Vec3 gpu_color = readback_color(readback.trace, pixel);
                const f32 color_error =
                    std::max({std::fabs(gpu_color.x - expected_color.x),
                              std::fabs(gpu_color.y - expected_color.y),
                              std::fabs(gpu_color.z - expected_color.z)});
                if (color_error > 5.0e-3f) {
                    ++result.color_errors_over_5m3;
                }
                if (color_error > result.maximum_color_error) {
                    result.maximum_color_error = color_error;
                    result.worst_color_x = x;
                    result.worst_color_y = y;
                    result.worst_expected_uv = expected_uv;
                    result.worst_expected_color = expected_color;
                    result.worst_gpu_color = gpu_color;
                }
            }
            if (gpu_hit) {
                ++result.gpu_hits;
            }
            if (expected_confidence_out != nullptr) {
                expected_confidence_out->push_back(expected_confidence);
            }
            ++result.compared;
        }
    }
    return result;
}

// Replay ssr_resolve_gather() on the recorded trace and compare every full-resolution texel with
// the GPU resolve target. Underflow-skipped silhouette texels are counted, not hidden.
//
// The GPU's exp flushes weights near the f32 normal/subnormal boundary; the CPU std::exp keeps a
// subnormal and normalises a single far tap. The measured boundary case in this readback is a
// 1.54e-38 maximum weight, so anything below this floor is a silhouette tap that cannot be
// compared meaningfully. It is counted in `underflow`, not silently dropped.
inline constexpr f32 kResolveWeightFloor = 1.0e-30f;
inline f32 resolve_maximum_tap_weight(const CourtyardReadback& readback, const Vec2& uv);

struct CourtyardResolveComparison {
    u32 total = 0;
    u32 compared = 0;
    u32 underflow = 0;
    u32 confident = 0;
    u32 non_finite = 0;
    f32 maximum_color_error = 0.0f;
    f32 maximum_confidence_error = 0.0f;
    u32 worst_confidence_x = 0;
    u32 worst_confidence_y = 0;
    f32 worst_gpu_confidence = 0.0f;
    f32 worst_expected_confidence = 0.0f;
    f32 worst_max_weight = 0.0f;
};

inline CourtyardResolveComparison compare_courtyard_resolve(
    const CourtyardReadback& readback, const std::vector<u16>* resolve_source = nullptr) {
    CourtyardResolveComparison result;
    // ssr.resolve samples the temporal accumulator when accumulation is active and the raw trace
    // otherwise. Callers on a temporal frame pass `resolve_input`.
    const std::vector<u16>& source =
        resolve_source != nullptr ? *resolve_source : readback.trace;
    const auto sample_reflection = [&readback, &source](u32 x, u32 y) {
        const usize pixel = static_cast<usize>(y) * readback.half_width + x;
        return renderer::SsrResolveTap{readback_color(source, pixel),
                                       readback_confidence(source, pixel)};
    };
    const auto sample_full_depth = [&readback](u32 x, u32 y) {
        return readback.depth[static_cast<usize>(y) * readback.width + x];
    };
    for (u32 y = 0; y < readback.height; ++y) {
        for (u32 x = 0; x < readback.width; ++x) {
            const Vec2 uv{(static_cast<f32>(x) + 0.5f) / static_cast<f32>(readback.width),
                          (static_cast<f32>(y) + 0.5f) / static_cast<f32>(readback.height)};
            const usize pixel = static_cast<usize>(y) * readback.width + x;
            const f32 gpu_confidence = readback_confidence(readback.reflection, pixel);
            const f32 maximum_weight = resolve_maximum_tap_weight(readback, uv);
            if (maximum_weight < kResolveWeightFloor) {
                ++result.underflow;
                ++result.total;
                continue;
            }
            const renderer::SsrResolveResult expected = renderer::ssr_resolve_gather(
                uv, readback.width, readback.height, readback.half_width, readback.half_height,
                readback.settings.resolve_depth_threshold, readback.view.near_plane,
                readback.view.far_plane, sample_reflection, sample_full_depth);
            const Vec3 gpu_color = readback_color(readback.reflection, pixel);
            result.maximum_color_error =
                std::max({result.maximum_color_error, std::fabs(gpu_color.x - expected.color.x),
                          std::fabs(gpu_color.y - expected.color.y),
                          std::fabs(gpu_color.z - expected.color.z)});
            const f32 confidence_error = std::fabs(gpu_confidence - expected.confidence);
            if (confidence_error > result.maximum_confidence_error) {
                result.maximum_confidence_error = confidence_error;
                result.worst_confidence_x = x;
                result.worst_confidence_y = y;
                result.worst_gpu_confidence = gpu_confidence;
                result.worst_expected_confidence = expected.confidence;
                result.worst_max_weight = maximum_weight;
            }
            if (!std::isfinite(gpu_confidence) || !std::isfinite(expected.confidence) ||
                !std::isfinite(gpu_color.x) || !std::isfinite(expected.color.x)) {
                ++result.non_finite;
            }
            if (gpu_confidence > 0.0f) {
                ++result.confident;
            }
            ++result.compared;
            ++result.total;
        }
    }
    return result;
}

// Replays ssr_temporal_accumulate() on one recorded frame and keeps the CPU persistent history,
// so a multi-frame test can compare it with the next frame's GPU history_read slot.
struct CourtyardTemporalComparison {
    u32 compared = 0;
    u32 accepted = 0;
    u32 output_mismatches = 0;
    u32 persistent_mismatches = 0;
    f32 maximum_color_error = 0.0f;
    f32 maximum_confidence_error = 0.0f;
    f32 maximum_persistent_color_error = 0.0f;
    f32 maximum_persistent_confidence_error = 0.0f;
    std::vector<renderer::SsrTemporalSample> persistent;
};

inline CourtyardTemporalComparison compare_courtyard_temporal(const CourtyardReadback& readback) {
    CourtyardTemporalComparison result;
    const usize half_pixels = static_cast<usize>(readback.half_width) * readback.half_height;
    result.persistent.assign(half_pixels, renderer::SsrTemporalSample{});
    const auto sample_trace = [&readback](u32 x, u32 y) {
        const usize pixel = static_cast<usize>(y) * readback.half_width + x;
        return renderer::SsrTemporalSample{readback_color(readback.trace, pixel),
                                           readback_confidence(readback.trace, pixel)};
    };
    const auto sample_history = [&readback](u32 x, u32 y) {
        const usize pixel = static_cast<usize>(y) * readback.half_width + x;
        return renderer::SsrTemporalSample{readback_color(readback.history_read, pixel),
                                           readback_confidence(readback.history_read, pixel)};
    };
    const renderer::SsrTemporalSettings temporal = readback.settings.temporal;
    for (u32 y = 0; y < readback.half_height; ++y) {
        for (u32 x = 0; x < readback.half_width; ++x) {
            const usize pixel = static_cast<usize>(y) * readback.half_width + x;
            const u32 full_x = std::min(x * 2u + 1u, readback.width - 1u);
            const u32 full_y = std::min(y * 2u + 1u, readback.height - 1u);
            const Vec2 uv{(static_cast<f32>(full_x) + 0.5f) / static_cast<f32>(readback.width),
                          (static_cast<f32>(full_y) + 0.5f) / static_cast<f32>(readback.height)};
            const Vec2 velocity{
                from_half(
                    readback.velocity[(static_cast<usize>(full_y) * readback.width + full_x) * 2u + 0u]),
                from_half(
                    readback.velocity[(static_cast<usize>(full_y) * readback.width + full_x) * 2u + 1u])};
            const Vec2 previous_uv = uv - velocity;
            renderer::SsrTemporalInputs inputs;
            inputs.uv = uv;
            inputs.current = sample_trace(x, y);
            inputs.velocity = velocity;
            inputs.surface.depth = readback.depth[static_cast<usize>(full_y) * readback.width + full_x];
            inputs.surface.normal = readback_world_normal(readback, full_x, full_y);
            inputs.surface.roughness = readback_roughness(readback, full_x, full_y);
            const u32 previous_full_x = static_cast<u32>(
                std::clamp(static_cast<i32>(previous_uv.x * static_cast<f32>(readback.width)), 0,
                           static_cast<i32>(readback.width) - 1));
            const u32 previous_full_y = static_cast<u32>(
                std::clamp(static_cast<i32>(previous_uv.y * static_cast<f32>(readback.height)), 0,
                           static_cast<i32>(readback.height) - 1));
            inputs.reprojected.depth =
                readback.depth[static_cast<usize>(previous_full_y) * readback.width + previous_full_x];
            inputs.reprojected.normal = readback_world_normal(readback, previous_full_x, previous_full_y);
            inputs.reprojected.roughness = readback_roughness(readback, previous_full_x, previous_full_y);
            const u32 previous_half_x = static_cast<u32>(
                std::clamp(static_cast<i32>(previous_uv.x * static_cast<f32>(readback.half_width)), 0,
                           static_cast<i32>(readback.half_width) - 1));
            const u32 previous_half_y = static_cast<u32>(
                std::clamp(static_cast<i32>(previous_uv.y * static_cast<f32>(readback.half_height)), 0,
                           static_cast<i32>(readback.half_height) - 1));
            inputs.history = sample_history(previous_half_x, previous_half_y);
            for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
                for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
                    const u32 tap_x = static_cast<u32>(std::clamp(static_cast<i32>(x) + offset_x, 0,
                                                                  static_cast<i32>(readback.half_width) - 1));
                    const u32 tap_y = static_cast<u32>(std::clamp(
                        static_cast<i32>(y) + offset_y, 0, static_cast<i32>(readback.half_height) - 1));
                    inputs.neighbourhood[static_cast<usize>((offset_y + 1) * 3 + offset_x + 1)] =
                        sample_trace(tap_x, tap_y);
                }
            }
            inputs.near_plane = readback.view.near_plane;
            inputs.far_plane = readback.view.far_plane;
            inputs.history_valid = true;
            inputs.reset = readback.frame_reset;
            const renderer::SsrTemporalResult expected = renderer::ssr_temporal_accumulate(inputs, temporal);
            const Vec3 gpu_color = readback_color(readback.resolve_input, pixel);
            const f32 gpu_confidence = readback_confidence(readback.resolve_input, pixel);
            result.maximum_color_error = std::max(
                {result.maximum_color_error, std::fabs(gpu_color.x - expected.color.x),
                 std::fabs(gpu_color.y - expected.color.y), std::fabs(gpu_color.z - expected.color.z)});
            result.maximum_confidence_error =
                std::max(result.maximum_confidence_error, std::fabs(gpu_confidence - expected.confidence));
            const Vec3 gpu_persistent_color = readback_color(readback.history_write, pixel);
            const f32 gpu_persistent_confidence = readback_confidence(readback.history_write, pixel);
            result.maximum_persistent_color_error =
                std::max({result.maximum_persistent_color_error,
                          std::fabs(gpu_persistent_color.x - expected.persistent.color.x),
                          std::fabs(gpu_persistent_color.y - expected.persistent.color.y),
                          std::fabs(gpu_persistent_color.z - expected.persistent.color.z)});
            result.maximum_persistent_confidence_error =
                std::max(result.maximum_persistent_confidence_error,
                         std::fabs(gpu_persistent_confidence - expected.persistent.confidence));
            if (expected.accepted) {
                ++result.accepted;
            }
            if (std::fabs(gpu_confidence - expected.confidence) > 2.0e-3f ||
                std::fabs(gpu_color.x - expected.color.x) > 2.0e-3f ||
                std::fabs(gpu_color.y - expected.color.y) > 2.0e-3f ||
                std::fabs(gpu_color.z - expected.color.z) > 2.0e-3f) {
                ++result.output_mismatches;
            }
            if (std::fabs(gpu_persistent_confidence - expected.persistent.confidence) > 2.0e-3f ||
                std::fabs(gpu_persistent_color.x - expected.persistent.color.x) > 2.0e-3f ||
                std::fabs(gpu_persistent_color.y - expected.persistent.color.y) > 2.0e-3f ||
                std::fabs(gpu_persistent_color.z - expected.persistent.color.z) > 2.0e-3f) {
                ++result.persistent_mismatches;
            }
            result.persistent[pixel] = expected.persistent;
            ++result.compared;
        }
    }
    return result;
}

// Compares the CPU persistent history from frame N with the GPU history_read texture of frame
// N + 1. Both are the same half-resolution pixel grid, so this is a direct texel comparison.
struct CourtyardHistoryComparison {
    u32 compared = 0;
    u32 mismatches = 0;
    f32 maximum_color_error = 0.0f;
    f32 maximum_confidence_error = 0.0f;
};

CourtyardHistoryComparison
inline compare_persistent_to_history(const std::vector<renderer::SsrTemporalSample>& cpu_persistent,
                              const std::vector<u16>& gpu_history) {
    CourtyardHistoryComparison result;
    if (gpu_history.size() != cpu_persistent.size() * 4u) {
        return result;
    }
    for (usize pixel = 0; pixel < cpu_persistent.size(); ++pixel) {
        const Vec3 gpu_color = readback_color(gpu_history, pixel);
        const f32 gpu_confidence = readback_confidence(gpu_history, pixel);
        const Vec3 cpu_color = cpu_persistent[pixel].color;
        const f32 cpu_confidence = cpu_persistent[pixel].confidence;
        result.maximum_color_error =
            std::max({result.maximum_color_error, std::fabs(gpu_color.x - cpu_color.x),
                      std::fabs(gpu_color.y - cpu_color.y), std::fabs(gpu_color.z - cpu_color.z)});
        result.maximum_confidence_error =
            std::max(result.maximum_confidence_error, std::fabs(gpu_confidence - cpu_confidence));
        if (std::fabs(gpu_confidence - cpu_confidence) > 2.0e-3f ||
            std::fabs(gpu_color.x - cpu_color.x) > 2.0e-3f ||
            std::fabs(gpu_color.y - cpu_color.y) > 2.0e-3f ||
            std::fabs(gpu_color.z - cpu_color.z) > 2.0e-3f) {
            ++result.mismatches;
        }
        ++result.compared;
    }
    return result;
}

// The resolve shader's bilateral weights are exp(-|d| / threshold). At a silhouette tap that is
// tens of metres away the weight drops below the smallest normal f32 and the GPU's exp flushes it
// to zero, so every tap contributes zero and the output alpha is exactly 0. The CPU oracle uses
// std::exp, which can still produce a subnormal and then normalises that single tap to 1. Such
// pixels cannot be compared meaningfully; they are counted separately rather than hidden.
inline f32 resolve_maximum_tap_weight(const CourtyardReadback& readback, const Vec2& uv) {
    const u32 center_full_x = std::min(
        static_cast<u32>(std::max(uv.x, 0.0f) * static_cast<f32>(readback.width)),
        readback.width - 1u);
    const u32 center_full_y = std::min(
        static_cast<u32>(std::max(uv.y, 0.0f) * static_cast<f32>(readback.height)),
        readback.height - 1u);
    const f32 center_linear = renderer::linearize_depth(
        readback.depth[static_cast<usize>(center_full_y) * readback.width + center_full_x],
        readback.view.near_plane, readback.view.far_plane);
    const f32 threshold = std::max(readback.settings.resolve_depth_threshold, 1.0e-3f);
    const u32 center_half_x = std::min(
        static_cast<u32>(std::max(uv.x, 0.0f) * static_cast<f32>(readback.half_width)),
        readback.half_width - 1u);
    const u32 center_half_y = std::min(
        static_cast<u32>(std::max(uv.y, 0.0f) * static_cast<f32>(readback.half_height)),
        readback.half_height - 1u);
    f32 maximum_weight = 0.0f;
    for (i32 offset_y = -1; offset_y <= 1; ++offset_y) {
        for (i32 offset_x = -1; offset_x <= 1; ++offset_x) {
            const u32 tap_x = static_cast<u32>(std::clamp(
                static_cast<i32>(center_half_x) + offset_x, 0,
                static_cast<i32>(readback.half_width) - 1));
            const u32 tap_y = static_cast<u32>(std::clamp(
                static_cast<i32>(center_half_y) + offset_y, 0,
                static_cast<i32>(readback.half_height) - 1));
            const std::array<u32, 2> full = renderer::ssr_resolve_tap_pixel(
                tap_x, tap_y, readback.width, readback.height);
            const f32 sample_linear = renderer::linearize_depth(
                readback.depth[static_cast<usize>(full[1]) * readback.width + full[0]],
                readback.view.near_plane, readback.view.far_plane);
            maximum_weight = std::max(
                maximum_weight, std::exp(-std::fabs(sample_linear - center_linear) / threshold));
        }
    }
    return maximum_weight;
}

