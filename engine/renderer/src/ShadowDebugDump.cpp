#include "whale/renderer/ShadowDebugDump.h"

#include "umbra/PagedShadowMap.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

namespace fs = std::filesystem;
using umbra::UmbraFramePlan;
using umbra::UmbraPageDraw;

constexpr const char* kDumpHeader = "# Whale shadow debug dump.";

void append_line(std::string& out, const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    const int written = std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    if (written > 0) {
        const usize count = static_cast<usize>(written) < sizeof buffer
                                ? static_cast<usize>(written)
                                : sizeof buffer - 1;
        out.append(buffer, count);
    }
    out.push_back('\n');
}

// Fixed formatting, no locale and no timestamps: identical plans must produce identical bytes.
std::string f32_text(f32 value) {
    if (value == 0.0f) {
        return "0";
    }
    char buffer[40];
    std::snprintf(buffer, sizeof buffer, "%.9g", static_cast<double>(value));
    return std::string(buffer);
}

std::string matrix_text(const Mat4& matrix) {
    std::string result;
    for (u32 element = 0; element < 16; ++element) {
        if (element != 0u) {
            result.push_back(',');
        }
        result += f32_text(matrix.m[element]);
    }
    return result;
}

std::string vec4_text(const Vec4& vector) {
    std::string result = f32_text(vector.x);
    result.push_back(',');
    result += f32_text(vector.y);
    result.push_back(',');
    result += f32_text(vector.z);
    result.push_back(',');
    result += f32_text(vector.w);
    return result;
}

const char* state_text(u32 state) {
    switch (state) {
    case umbra::kPageStateDirty:
        return "DIRTY";
    case umbra::kPageStateCached:
        return "CACHED";
    case umbra::kPageStateStale:
        return "STALE";
    default:
        return "UNMAPPED";
    }
}

// One line per shadow/page request. Key collisions (identical clipmap/level/x/y/coord space) are
// assigned increasing ordinals; unique keys keep ordinal 0.
struct RequestRecord {
    i32 clipmap = -1;
    u32 level = 0;
    i32 x = 0;
    i32 y = 0;
    bool absolute = false;
    const char* kind = "";
    const char* cache_mode = "";
    u32 slot = 0;
    u32 confidence = 0;
    bool rendered = false;
    u32 ordinal = 0;
};

auto request_sort_key(const RequestRecord& request) {
    return std::make_tuple(request.clipmap, request.level, request.x, request.y, request.absolute,
                           request.slot, std::string_view(request.kind),
                           std::string_view(request.cache_mode));
}

auto request_collision_key(const RequestRecord& request) {
    return std::make_tuple(request.clipmap, request.level, request.x, request.y, request.absolute);
}

std::vector<RequestRecord> build_requests(const UmbraFramePlan& plan) {
    std::vector<RequestRecord> requests;
    requests.reserve(plan.pages.size() + 64u);

    // Dirty pages that build_frame() asked the renderer to service this frame. Their absolute
    // page keys come straight from the plan; a page in this list is always rendered this frame.
    for (const UmbraPageDraw& draw : plan.pages) {
        RequestRecord request;
        request.clipmap = static_cast<i32>(draw.key.clipmap);
        request.level = draw.key.level;
        request.x = draw.key.x;
        request.y = draw.key.y;
        request.absolute = true;
        request.kind = "PageDraw";
        request.cache_mode = "DIRTY";
        request.slot = draw.slot;
        request.confidence = 255u;
        request.rendered = true;
        requests.push_back(request);
    }

    // Resident pages described by the page table. The table stores local window coordinates, so
    // these are tagged as local; clipmap -1 means "not encoded in the table entry".
    const u32 level_count = static_cast<u32>(plan.gpu.params.x);
    const u32 axis = level_count != 0u && plan.gpu.levels[0].grid.x >= 1.0f
                         ? static_cast<u32>(plan.gpu.levels[0].grid.x)
                         : umbra::kPagesPerLevelAxis;
    for (u32 index = 0; index < umbra::kMaxPageTableEntries; ++index) {
        const u32 entry = plan.table.entries[index];
        if (entry == 0u) {
            continue;
        }
        const u32 state = (entry >> 20u) & 3u;
        const u32 local = index % umbra::kPagesPerLevel;
        RequestRecord request;
        request.clipmap = -1;
        request.level = index / umbra::kPagesPerLevel;
        request.x = static_cast<i32>(local % axis);
        request.y = static_cast<i32>(local / axis);
        request.absolute = false;
        request.kind = "CacheEntry";
        request.cache_mode = state_text(state);
        request.slot = entry & 0xFFFu;
        request.confidence = (entry >> 12u) & 0xFFu;
        request.rendered = (entry & umbra::kPageRenderedThisFrameBit) != 0u;
        requests.push_back(request);
    }

    std::stable_sort(requests.begin(), requests.end(), [](const RequestRecord& lhs,
                                                          const RequestRecord& rhs) {
        return request_sort_key(lhs) < request_sort_key(rhs);
    });
    for (usize index = 0; index < requests.size(); ++index) {
        if (index != 0u &&
            request_collision_key(requests[index]) == request_collision_key(requests[index - 1u])) {
            requests[index].ordinal = requests[index - 1u].ordinal + 1u;
        }
    }
    return requests;
}

struct DrawRecord {
    u32 slot = 0;
    u32 level = 0;
    i32 clipmap = 0;
    i32 x = 0;
    i32 y = 0;
    const Mat4* view_proj = nullptr;
    u32 ordinal = 0;
};

std::vector<DrawRecord> build_draws(const UmbraFramePlan& plan) {
    std::vector<DrawRecord> draws;
    draws.reserve(plan.pages.size());
    for (const UmbraPageDraw& draw : plan.pages) {
        DrawRecord record;
        record.slot = draw.slot;
        record.level = draw.level;
        record.clipmap = static_cast<i32>(draw.key.clipmap);
        record.x = draw.key.x;
        record.y = draw.key.y;
        record.view_proj = &draw.view_proj;
        draws.push_back(record);
    }
    std::stable_sort(draws.begin(), draws.end(), [](const DrawRecord& lhs, const DrawRecord& rhs) {
        return std::make_tuple(lhs.clipmap, lhs.level, lhs.x, lhs.y, lhs.slot) <
               std::make_tuple(rhs.clipmap, rhs.level, rhs.x, rhs.y, rhs.slot);
    });
    for (usize index = 0; index < draws.size(); ++index) {
        draws[index].ordinal = static_cast<u32>(index);
    }
    return draws;
}

void append_uniform_section(std::string& out, const UmbraFramePlan& plan) {
    const auto& gpu = plan.gpu;
    append_line(out, "# CSM-style fields mirrored from UmbraGpuParams (the CPU-side shadow uniforms)");
    append_line(out, "csm.level_count=%s", f32_text(gpu.params.x).c_str());
    append_line(out, "csm.physical_pages=%s", f32_text(gpu.params.y).c_str());
    append_line(out, "csm.max_age_frames=%s", f32_text(gpu.params.z).c_str());
    append_line(out, "csm.fade_fraction=%s", f32_text(gpu.params.w).c_str());
    append_line(out, "csm.light_direction=%s", vec4_text(gpu.light_direction).c_str());
    append_line(out, "csm.debug_view=%s", f32_text(gpu.debug.x).c_str());
    append_line(out, "csm.page_size=%s", f32_text(gpu.debug.y).c_str());
    append_line(out, "csm.pcss_enabled=%s", f32_text(gpu.pcss.x).c_str());
    append_line(out, "csm.pcss_light_size=%s", f32_text(gpu.pcss.y).c_str());
    append_line(out, "csm.pcss_max_penumbra=%s", f32_text(gpu.pcss.z).c_str());
    append_line(out, "csm.pcss_receiver_slope_bias=%s", f32_text(gpu.pcss.w).c_str());
    append_line(out, "csm.pcss_blocker_samples=%s", f32_text(gpu.pcss_samples.x).c_str());
    append_line(out, "csm.pcss_filter_samples=%s", f32_text(gpu.pcss_samples.y).c_str());

    // Whale maps each CSM cascade onto one Umbra clipmap level. Only active levels are emitted.
    const u32 level_count = std::min(static_cast<u32>(gpu.params.x),
                                     static_cast<u32>(umbra::kMaxLevels));
    for (u32 level = 0; level < level_count; ++level) {
        const auto& entry = gpu.levels[level];
        append_line(out, "csm.level[%u].grid=%s", level, vec4_text(entry.grid).c_str());
        append_line(out, "csm.level[%u].bias=%s", level, vec4_text(entry.bias).c_str());
        append_line(out, "csm.level[%u].world_to_clip=%s", level,
                    matrix_text(entry.world_to_clip).c_str());
    }

    append_line(out, "# Local page fields: resident page-table entries, stable-sorted by index.");
    for (u32 index = 0; index < umbra::kMaxPageTableEntries; ++index) {
        const u32 entry = plan.table.entries[index];
        if (entry == 0u) {
            continue;
        }
        append_line(out, "local_page[%u] slot=%u state=%s confidence=%u rendered=%u", index,
                    entry & 0xFFFu, state_text((entry >> 20u) & 3u), (entry >> 12u) & 0xFFu,
                    (entry & umbra::kPageRenderedThisFrameBit) != 0u ? 1u : 0u);
    }
}

std::string build_manifest(const std::string& label) {
    std::string out;
    append_line(out, "# Whale shadow-setup debug dump (CPU-only, opt-in)");
    append_line(out, "%s", kDumpHeader);
    append_line(out, "label=%s", label.c_str());
    append_line(out, "renderer_count=1");
    append_line(out, "# Whale has one shadow renderer (index 0). Its Umbra atlas pages are");
    append_line(out, "# addressed by physical slot index; see renderer_000.txt.");
    append_line(out, "artifact=renderer_000.txt");
    return out;
}

std::string build_renderer_dump(const UmbraFramePlan& plan) {
    std::string out;
    append_line(out, "# Whale shadow-setup debug dump - renderer 0");
    append_line(out, "%s", kDumpHeader);
    append_line(out, "# Sections: requests, mesh_draw_commands, shadow_uniforms.");
    append_line(out, "");

    append_line(out, "[requests]");
    append_line(out, "# ordinal kind cache_mode coord_space clipmap level x y slot confidence "
                     "rendered key=<clipmap,level,x,y>");
    for (const RequestRecord& request : build_requests(plan)) {
        append_line(out, "%u %s %s %s %d %u %d %d %u %u %u key=%d,%u,%d,%d", request.ordinal,
                    request.kind, request.cache_mode, request.absolute ? "absolute" : "local",
                    request.clipmap, request.level, request.x, request.y, request.slot,
                    request.confidence, request.rendered ? 1u : 0u, request.clipmap, request.level,
                    request.x, request.y);
    }

    append_line(out, "");
    append_line(out, "[mesh_draw_commands]");
    append_line(out, "# ordinal slot level clipmap x y view_proj=<m0..m15>");
    for (const DrawRecord& draw : build_draws(plan)) {
        append_line(out, "%u %u %u %d %d %d view_proj=%s", draw.ordinal, draw.slot, draw.level,
                    draw.clipmap, draw.x, draw.y, matrix_text(*draw.view_proj).c_str());
    }

    append_line(out, "");
    append_line(out, "[shadow_uniforms]");
    append_uniform_section(out, plan);
    return out;
}

bool write_text_file(const fs::path& path, const std::string& text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.flush();
    return static_cast<bool>(stream);
}

} // namespace

ShadowDebugDump::ShadowDebugDump(ShadowDebugDumpConfig config)
    : root_(std::move(config.root)), clear_hook_(std::move(config.clear_hook)) {}

std::string ShadowDebugDump::sanitize_label(std::string_view label) {
    if (label.empty()) {
        return {};
    }
    for (const char character : label) {
        const bool allowed = (character >= 'a' && character <= 'z') ||
                             (character >= 'A' && character <= 'Z') ||
                             (character >= '0' && character <= '9') || character == '_' ||
                             character == '-' || character == '/' || character == '.';
        if (!allowed) {
            return {};
        }
    }
    // A leading/trailing slash would either escape the root or produce an empty component.
    if (label.front() == '/' || label.back() == '/') {
        return {};
    }
    usize start = 0;
    while (true) {
        const usize separator = label.find('/', start);
        const std::string_view component =
            label.substr(start, separator == std::string_view::npos ? std::string_view::npos
                                                                    : separator - start);
        if (component.empty()) {
            return {};
        }
        bool dots_only = true;
        for (const char character : component) {
            if (character != '.') {
                dots_only = false;
                break;
            }
        }
        // Rejects ".", "..", "...", and any other all-dot component before it reaches the
        // filesystem, including nested forms such as "a/../b".
        if (dots_only) {
            return {};
        }
        if (separator == std::string_view::npos) {
            break;
        }
        start = separator + 1u;
    }
    return std::string(label);
}

bool ShadowDebugDump::clear_label(const fs::path& directory) {
    if (clear_hook_) {
        return clear_hook_(directory);
    }
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    return !error;
}

bool ShadowDebugDump::arm(std::string label) {
    armed_ = false;
    pending_label_ = std::move(label);
    const std::string safe = sanitize_label(pending_label_);
    if (!safe.empty() && !clear_label(root_ / safe)) {
        // A failed clear cancels the dump; the caller must re-arm after fixing storage.
        return false;
    }
    armed_ = true;
    return true;
}

void ShadowDebugDump::disarm() noexcept {
    armed_ = false;
    pending_label_.clear();
}

ShadowDebugDumpStatus ShadowDebugDump::dump_frame(const UmbraFramePlan& plan) {
    if (!armed_) {
        return ShadowDebugDumpStatus::Disabled;
    }
    armed_ = false; // one-shot: consume the arm before any fallible work

    std::string safe = sanitize_label(pending_label_);
    if (safe.empty()) {
        ++frame_counter_;
        safe = "Frame" + std::to_string(frame_counter_);
    }
    const fs::path directory = root_ / safe;
    if (!clear_label(directory)) {
        return ShadowDebugDumpStatus::ClearFailed;
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        return ShadowDebugDumpStatus::WriteFailed;
    }
    if (!write_text_file(directory / "manifest.txt", build_manifest(safe)) ||
        !write_text_file(directory / "renderer_000.txt", build_renderer_dump(plan))) {
        return ShadowDebugDumpStatus::WriteFailed;
    }
    return ShadowDebugDumpStatus::Written;
}

fs::path ShadowDebugDump::label_directory(std::string_view label) const {
    std::string safe = sanitize_label(label);
    if (safe.empty()) {
        safe = "Frame" + std::to_string(frame_counter_ + 1u);
    }
    return root_ / safe;
}

ShadowDebugDump& default_shadow_debug_dump() {
    static ShadowDebugDump instance;
    return instance;
}

} // namespace whale::renderer
