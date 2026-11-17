#include "test_framework.h"

#include "whale/game/ScreenshotCapture.h"

#include <string>

using namespace whale;
using namespace whale::game;

namespace {

// The gate and its counters are process-wide. Restore the caller's switch and
// clear the counters on both entry and exit so an early REQUIRE cannot leak
// state into a neighbouring case.
struct ScreenshotGuard {
    explicit ScreenshotGuard(bool enabled) : previous_(screenshot_refusal_guard_enabled()) {
        reset_screenshot_capture_stats();
        set_screenshot_refusal_guard_enabled(enabled);
    }
    ~ScreenshotGuard() {
        set_screenshot_refusal_guard_enabled(previous_);
        reset_screenshot_capture_stats();
    }
    ScreenshotGuard(const ScreenshotGuard&) = delete;
    ScreenshotGuard& operator=(const ScreenshotGuard&) = delete;

private:
    bool previous_;
};

} // namespace

TEST_CASE(screenshot_decision_gate_off_parity) {
    ScreenshotGuard guard(false);
    CHECK(!screenshot_refusal_guard_enabled());

    // Even the worst combination of inputs is inert with the gate off: the
    // legacy staging / write path runs unchanged and no counter moves.
    const ScreenshotDecision decision =
        evaluate_screenshot_capture(false, false, false, false, false);
    CHECK(decision.accept);
    CHECK(decision.refusal == ScreenshotRefusal::None);
    CHECK(decision.reason.empty());

    const ScreenshotCaptureStats stats = screenshot_capture_stats();
    CHECK(stats.decisions == 0);
    CHECK(stats.refusals == 0);
    CHECK(stats.accepted == 0);
    CHECK(stats.no_device == 0);
    CHECK(stats.frame_not_rendered == 0);
    CHECK(stats.capture_rejected == 0);
    CHECK(stats.readback_failed == 0);
    CHECK(stats.encode_failed == 0);
}

TEST_CASE(screenshot_decision_no_device) {
    ScreenshotGuard guard(true);

    const ScreenshotDecision decision = evaluate_screenshot_capture(false, true, true);
    CHECK(!decision.accept);
    CHECK(decision.refusal == ScreenshotRefusal::NoDevice);
    CHECK(decision.reason.find("render device") != std::string::npos);
    CHECK(decision.reason.find("headless") != std::string::npos);
    // The helper is pure: it produces only a verdict and a reason, never a
    // pixel buffer or a file path, so no PNG can be written by a refusal.
    CHECK(decision.reason.find(".png") == std::string::npos);

    CHECK(screenshot_capture_decisions() == 1);
    CHECK(screenshot_capture_refusals() == 1);
    CHECK(screenshot_capture_no_device() == 1);
    CHECK(screenshot_capture_accepted() == 0);
}

TEST_CASE(screenshot_decision_frame_not_rendered) {
    ScreenshotGuard guard(true);

    const ScreenshotDecision decision = evaluate_screenshot_capture(true, false, true);
    CHECK(!decision.accept);
    CHECK(decision.refusal == ScreenshotRefusal::FrameNotRendered);
    CHECK(decision.reason.find("frame") != std::string::npos);
    CHECK(decision.reason.find("render") != std::string::npos);

    CHECK(screenshot_capture_decisions() == 1);
    CHECK(screenshot_capture_refusals() == 1);
    CHECK(screenshot_capture_frame_not_rendered() == 1);
    CHECK(screenshot_capture_no_device() == 0);
}

TEST_CASE(screenshot_decision_capture_rejected) {
    ScreenshotGuard guard(true);

    const ScreenshotDecision decision = evaluate_screenshot_capture(true, true, false);
    CHECK(!decision.accept);
    CHECK(decision.refusal == ScreenshotRefusal::CaptureRejected);
    CHECK(decision.reason.find("capture_texture") != std::string::npos);
    CHECK(decision.reason.find("check format/staging") != std::string::npos);

    CHECK(screenshot_capture_decisions() == 1);
    CHECK(screenshot_capture_refusals() == 1);
    CHECK(screenshot_capture_capture_rejected() == 1);
}

TEST_CASE(screenshot_decision_readback_and_encode_failures) {
    ScreenshotGuard guard(true);

    const ScreenshotDecision readback = evaluate_screenshot_capture(true, true, true, false, true);
    CHECK(!readback.accept);
    CHECK(readback.refusal == ScreenshotRefusal::ReadbackFailed);
    CHECK(readback.reason.find("readback") != std::string::npos);

    const ScreenshotDecision encode = evaluate_screenshot_capture(true, true, true, true, false);
    CHECK(!encode.accept);
    CHECK(encode.refusal == ScreenshotRefusal::EncodeFailed);
    CHECK(encode.reason.find("PNG encode") != std::string::npos);

    const ScreenshotCaptureStats stats = screenshot_capture_stats();
    CHECK(stats.decisions == 2);
    CHECK(stats.refusals == 2);
    CHECK(stats.accepted == 0);
    CHECK(stats.readback_failed == 1);
    CHECK(stats.encode_failed == 1);
}

TEST_CASE(screenshot_decision_success_and_idempotence) {
    ScreenshotGuard guard(true);

    const ScreenshotDecision first = evaluate_screenshot_capture(true, true, true);
    CHECK(first.accept);
    CHECK(first.refusal == ScreenshotRefusal::None);
    CHECK(first.reason.empty());
    CHECK(screenshot_capture_decisions() == 1);
    CHECK(screenshot_capture_accepted() == 1);
    CHECK(screenshot_capture_refusals() == 0);

    // Repeated evaluation of identical inputs is stable and simply adds one
    // more decision/accepted count; no refusal appears.
    const ScreenshotDecision second = evaluate_screenshot_capture(true, true, true, true, true);
    CHECK(second.accept);
    CHECK(second.refusal == ScreenshotRefusal::None);
    CHECK(second.reason == first.reason);
    CHECK(screenshot_capture_decisions() == 2);
    CHECK(screenshot_capture_accepted() == 2);
    CHECK(screenshot_capture_refusals() == 0);

    reset_screenshot_capture_stats();
    const ScreenshotCaptureStats reset = screenshot_capture_stats();
    CHECK(reset.decisions == 0);
    CHECK(reset.refusals == 0);
    CHECK(reset.accepted == 0);
    CHECK(reset.no_device == 0);
    CHECK(reset.frame_not_rendered == 0);
    CHECK(reset.capture_rejected == 0);
    CHECK(reset.readback_failed == 0);
    CHECK(reset.encode_failed == 0);

    const ScreenshotDecision after_reset = evaluate_screenshot_capture(true, true, true);
    CHECK(after_reset.accept);
    CHECK(after_reset.refusal == ScreenshotRefusal::None);
    CHECK(screenshot_capture_decisions() == 1);
    CHECK(screenshot_capture_accepted() == 1);
}
