#pragma once

#include "whale/core/Config.h"

#include <atomic>
#include <string>

namespace whale::game {


// of writing an opaque black image when the process cannot render
// — no source was copied.
//
// Whale has no FApp::CanEverRender(), no -nullrhi switch and no toolset agent,
// so the predicate here is NOT a process-wide "app can ever render" flag. It is
// the conjunction of the concrete facts available at the screenshot choke point:
// device usable (a created device with a non-zero swapchain)
// && this frame actually rendered
// && capture_texture accepted the staging target
// && the staged bytes were readable
// && the PNG encoder published a file
// The gate is an additive, opt-in diagnostic (default OFF = current bytes). The
// error text is Whale-styled and the nonzero exit is a gated diagnostic code,
// NOT a the reference script error propagated to a toolset caller.
enum class ScreenshotRefusal {
    None,
    NoDevice,
    FrameNotRendered,
    CaptureRejected,
    ReadbackFailed,
    EncodeFailed,
};

struct ScreenshotDecision {
    bool accept = false;
    ScreenshotRefusal refusal = ScreenshotRefusal::None;
    std::string reason;
};

// Gated diagnostic exit code used by GameApp when a screenshot is refused.
constexpr int kScreenshotRefusalExit = 4;

namespace screenshot_capture_detail {
inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<u64>& decisions_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& refusals_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& accepted_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& no_device_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& frame_not_rendered_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& capture_rejected_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& readback_failed_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& encode_failed_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
} // namespace screenshot_capture_detail

inline void set_screenshot_refusal_guard_enabled(bool enabled) noexcept {
    screenshot_capture_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool screenshot_refusal_guard_enabled() noexcept {
    return screenshot_capture_detail::gate().load(std::memory_order_relaxed);
}

// Pure decision helper: no filesystem, device or logging side effects. With the
// gate OFF it returns {true, None, ""} without touching any counter (legacy path
// is byte-identical). With the gate ON the first failing predicate wins, so each
// refusal has a distinct reason naming the cause and a concrete remedy.
[[nodiscard]] ScreenshotDecision evaluate_screenshot_capture(bool device_usable,
                                                             bool frame_rendered,
                                                             bool capture_accepted,
                                                             bool readback_ok = true,
                                                             bool encode_ok = true);

struct ScreenshotCaptureStats {
    u64 decisions = 0;
    u64 refusals = 0;
    u64 accepted = 0;
    u64 no_device = 0;
    u64 frame_not_rendered = 0;
    u64 capture_rejected = 0;
    u64 readback_failed = 0;
    u64 encode_failed = 0;
};

[[nodiscard]] inline ScreenshotCaptureStats screenshot_capture_stats() noexcept {
    return ScreenshotCaptureStats{
        screenshot_capture_detail::decisions_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::refusals_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::accepted_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::no_device_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::frame_not_rendered_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::capture_rejected_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::readback_failed_counter().load(std::memory_order_relaxed),
        screenshot_capture_detail::encode_failed_counter().load(std::memory_order_relaxed)};
}

[[nodiscard]] inline u64 screenshot_capture_decisions() noexcept {
    return screenshot_capture_detail::decisions_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_refusals() noexcept {
    return screenshot_capture_detail::refusals_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_accepted() noexcept {
    return screenshot_capture_detail::accepted_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_no_device() noexcept {
    return screenshot_capture_detail::no_device_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_frame_not_rendered() noexcept {
    return screenshot_capture_detail::frame_not_rendered_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_capture_rejected() noexcept {
    return screenshot_capture_detail::capture_rejected_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_readback_failed() noexcept {
    return screenshot_capture_detail::readback_failed_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 screenshot_capture_encode_failed() noexcept {
    return screenshot_capture_detail::encode_failed_counter().load(std::memory_order_relaxed);
}

inline void reset_screenshot_capture_stats() noexcept {
    screenshot_capture_detail::decisions_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::refusals_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::accepted_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::no_device_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::frame_not_rendered_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::capture_rejected_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::readback_failed_counter().store(0, std::memory_order_relaxed);
    screenshot_capture_detail::encode_failed_counter().store(0, std::memory_order_relaxed);
}

} // namespace whale::game
