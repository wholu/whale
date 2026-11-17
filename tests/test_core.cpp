#include "whale/core/Config.h"
#include "whale/core/Log.h"
#include "whale/core/Time.h"
#include "whale/math/Vec.h"
#include "test_framework.h"

using namespace whale;

TEST_CASE(platform_static_assumptions) {
    static_assert(sizeof(void*) == 8);
    static_assert(sizeof(u64) == 8);
    static_assert(sizeof(f32) == 4);

    CHECK(kArchX64 || kArchArm64);
    CHECK(sizeof(Vec3) == 12);
}

TEST_CASE(clock_is_monotonic) {
    Clock clock;
    const f64 first = clock.elapsed_seconds();
    const f64 second = clock.elapsed_seconds();
    CHECK(first >= 0.0);
    CHECK(second >= first);
}

TEST_CASE(frame_timer_reports_delta) {
    FrameTimer timer;
    timer.tick();
    timer.tick();

    CHECK(timer.frame_index() == 2);
    CHECK(timer.raw_delta_seconds() >= 0.0);
    CHECK(timer.smoothed_delta_seconds() >= 0.0);
    CHECK(timer.total_seconds() >= 0.0);
}

TEST_CASE(logger_accepts_messages) {
    log_init("whale_tests", LogLevel::Trace);
    log_write(LogLevel::Info, "test", "structured log message");
    log(LogLevel::Debug, "test", "formatted {} {}", 1, "two");

    log_set_level(LogLevel::Error);
    CHECK(log_level() == LogLevel::Error);

    log(LogLevel::Info, "test", "this should be suppressed");
    log_shutdown();
}
