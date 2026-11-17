#include "whale/game/ScreenshotCapture.h"

namespace whale::game {

ScreenshotDecision evaluate_screenshot_capture(bool device_usable, bool frame_rendered,
                                              bool capture_accepted, bool readback_ok,
                                              bool encode_ok) {
    // Legacy path: the helper is inert and no counter moves. GameApp keeps its
    // exact staging / readback / write sequence and INFO log when the gate is off.
    if (!screenshot_refusal_guard_enabled()) {
        return ScreenshotDecision{true, ScreenshotRefusal::None, {}};
    }

    screenshot_capture_detail::decisions_counter().fetch_add(1, std::memory_order_relaxed);

    ScreenshotDecision decision;
    if (!device_usable) {
        decision = {false, ScreenshotRefusal::NoDevice,
                    "no render device - restart with a graphics backend or use --headless "
                    "snapshot path"};
        screenshot_capture_detail::no_device_counter().fetch_add(1, std::memory_order_relaxed);
    } else if (!frame_rendered) {
        decision = {false, ScreenshotRefusal::FrameNotRendered,
                    "frame did not render - no pixels were produced; retry after a successful "
                    "present"};
        screenshot_capture_detail::frame_not_rendered_counter().fetch_add(1,
                                                                          std::memory_order_relaxed);
    } else if (!capture_accepted) {
        decision = {false, ScreenshotRefusal::CaptureRejected,
                    "capture_texture refused - check format/staging"};
        screenshot_capture_detail::capture_rejected_counter().fetch_add(1,
                                                                        std::memory_order_relaxed);
    } else if (!readback_ok) {
        decision = {false, ScreenshotRefusal::ReadbackFailed,
                    "readback failed - the staging buffer could not be read"};
        screenshot_capture_detail::readback_failed_counter().fetch_add(1,
                                                                       std::memory_order_relaxed);
    } else if (!encode_ok) {
        decision = {false, ScreenshotRefusal::EncodeFailed,
                    "PNG encode failed - no screenshot was published"};
        screenshot_capture_detail::encode_failed_counter().fetch_add(1,
                                                                     std::memory_order_relaxed);
    } else {
        decision = {true, ScreenshotRefusal::None, {}};
        screenshot_capture_detail::accepted_counter().fetch_add(1, std::memory_order_relaxed);
        return decision;
    }

    screenshot_capture_detail::refusals_counter().fetch_add(1, std::memory_order_relaxed);
    return decision;
}

} // namespace whale::game
