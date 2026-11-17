#pragma once

// Opt-in, CPU-only shadow-setup debug dump harness.
//

// this is an independently Whale-style diagnostic, not copied code.
//
// Whale has a single shadow renderer (the Umbra paged atlas). Its output is mapped to renderer
// index 0; physical page slots are the per-renderer slot indices. There is no GPU work here:
// the harness serialises a finished UmbraFramePlan only.
//
// Artifact layout (one directory per sanitized label, under root):
//   <root>/<label>/manifest.txt          metadata and the single-renderer mapping note
//   <root>/<label>/renderer_000.txt      one file per renderer index; sections:
//                                         [requests], [mesh_draw_commands], [shadow_uniforms]
// No other files are produced. Writes use binary mode and fixed float formatting, so identical
// plans always produce byte-identical files regardless of object addresses or wall-clock time.

#include "whale/core/Config.h"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace whale::renderer::umbra {
struct UmbraFramePlan;
}

namespace whale::renderer {

enum class ShadowDebugDumpStatus {
    Disabled,    // not armed: the call was a strict no-op
    Written,     // artifact written and the one-shot arm consumed
    ClearFailed, // stale-file clear failed; the dump was cancelled
    WriteFailed, // directory creation or file write failed
};

struct ShadowDebugDumpConfig {
    // Base directory for all label directories. Relative paths are resolved by the process CWD.
    std::filesystem::path root{"shadow-debug-dumps"};

    // Custom storage hook, primarily for tests. When set it is called instead of
    // std::filesystem::remove_all to clear a label directory; returning false cancels the dump.
    std::function<bool(const std::filesystem::path&)> clear_hook;
};

// Single-threaded, one-shot dump controller. Arm once from the host chain after
// PagedShadowMap::build_frame() has returned its complete CPU-only plan, then call dump_frame()
// at the integration point (after build_frame, before GPU encoding / uniform writes).
class ShadowDebugDump {
public:
    ShadowDebugDump() = default;
    explicit ShadowDebugDump(ShadowDebugDumpConfig config);

    ShadowDebugDump(const ShadowDebugDump&) = delete;
    ShadowDebugDump& operator=(const ShadowDebugDump&) = delete;
    ShadowDebugDump(ShadowDebugDump&&) = delete;
    ShadowDebugDump& operator=(ShadowDebugDump&&) = delete;

    // Returns a safe relative directory name, or an empty string when the label is empty or
    // unsafe. Unsafe means: a character outside [A-Za-z0-9_/-.], a leading/trailing/doubled '/',
    // an empty component, or a component made only of dots (".", "..", "..." — no traversal).
    // An empty result is a request for the Frame<N> fallback, not a path component.
    [[nodiscard]] static std::string sanitize_label(std::string_view label);

    // Arm for the NEXT dump_frame() call only. Re-arming with a non-empty label clears that
    // label's directory first; a failed clear cancels the arm and returns false.
    [[nodiscard]] bool arm(std::string label);

    // Cancel a pending arm without writing anything.
    void disarm() noexcept;

    [[nodiscard]] bool armed() const noexcept { return armed_; }

    // No-op unless armed. Consumes the arm whether or not the write succeeds.
    [[nodiscard]] ShadowDebugDumpStatus dump_frame(const umbra::UmbraFramePlan& plan);

    // Preview of the directory a label resolves to. For an empty label the preview uses the
    // next monotonic frame number, matching dump_frame()'s fallback.
    [[nodiscard]] std::filesystem::path label_directory(std::string_view label) const;

    [[nodiscard]] u64 frame_counter() const noexcept { return frame_counter_; }
    [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }

private:
    [[nodiscard]] bool clear_label(const std::filesystem::path& directory);

    std::filesystem::path root_{"shadow-debug-dumps"};
    std::function<bool(const std::filesystem::path&)> clear_hook_;
    std::string pending_label_;
    u64 frame_counter_ = 0;
    bool armed_ = false;
};

// Process-wide instance for the host chain (single-threaded by design). Convenience only;
// tests use local instances so their state stays isolated.
[[nodiscard]] ShadowDebugDump& default_shadow_debug_dump();

} // namespace whale::renderer
