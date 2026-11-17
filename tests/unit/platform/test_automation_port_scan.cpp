// Bounded direct-trace-style port scan for the automation host.
//


// AutoQuit, so the "no session that never listens" rule is inherited from the
// host's existing failed-start exit(1), not faked here; Whale's --port 0 is
// OS-ephemeral (not the reference's default port), so the gate skips 0. The gate is
// process-wide and restored by ScanGuard even when a REQUIRE exits a case early.

#include "test_framework.h"
#include "whale/automation/AutomationPortScan.h"

#include <string>
#include <vector>

using namespace whale;

namespace {

struct ScanGuard {
    explicit ScanGuard(bool enabled) {
        automation::reset_automation_port_scan_stats();
        automation::set_automation_port_scan_enabled(enabled);
    }
    ~ScanGuard() {
        automation::set_automation_port_scan_enabled(false);
        automation::reset_automation_port_scan_stats();
    }
    ScanGuard(const ScanGuard&) = delete;
    ScanGuard& operator=(const ScanGuard&) = delete;
};

} // namespace

// (1) Gate-off parity: planning helpers still compute, but no counter moves and
// the gate stays off (the CLI path is untouched when the gate is not enabled).
TEST_CASE(automation_port_scan_gate_off_parity) {
    ScanGuard guard(false);
    CHECK(!automation::automation_port_scan_enabled());

    const auto plan = automation::automation_port_scan_plan(60000u);
    const auto candidates = automation::automation_port_candidates(60000u);
    CHECK(plan.attempts == 16u);
    CHECK(candidates.size() == 16u);

    const auto stats = automation::automation_port_scan_stats();
    CHECK(stats.scans == 0u);
    CHECK(stats.bind_attempts == 0u);
    CHECK(stats.fallbacks == 0u);
    CHECK(stats.total_failures == 0u);

 // Toggling the gate alone is not a scan; counters must remain untouched.
    automation::set_automation_port_scan_enabled(true);
    CHECK(automation::automation_port_scan_enabled());
    CHECK(automation::automation_port_scan_stats().scans == 0u);
    automation::set_automation_port_scan_enabled(false);
}

// (2) A mid-range request scans exactly 16 consecutive ports, no wrap.
TEST_CASE(automation_port_scan_plan_60000_bounded) {
    ScanGuard guard(true);
    const auto plan = automation::automation_port_scan_plan(60000u);
    CHECK(plan.first == 60000u);
    CHECK(plan.last == 60015u);
    CHECK(plan.attempts == 16u);
    CHECK(!plan.wrapped_stop);

    const auto candidates = automation::automation_port_candidates(60000u);
    REQUIRE(candidates.size() == 16u);
    CHECK(candidates.front() == 60000u);
    CHECK(candidates.back() == 60015u);
    for (u32 index = 0; index < candidates.size(); ++index) {
        CHECK(candidates[index] == 60000u + index);
    }
}

// (3) Near 65535 the range is truncated, never wrapped to 0/1.
TEST_CASE(automation_port_scan_plan_65530_no_wrap) {
    ScanGuard guard(true);
    const auto plan = automation::automation_port_scan_plan(65530u);
    CHECK(plan.first == 65530u);
    CHECK(plan.last == 65535u);
    CHECK(plan.attempts == 6u);
    CHECK(plan.wrapped_stop);

    const auto candidates = automation::automation_port_candidates(65530u);
    REQUIRE(candidates.size() == 6u);
    CHECK(candidates.front() == 65530u);
    CHECK(candidates.back() == 65535u);
    for (const u32 port : candidates) {
        CHECK(port >= 65530u);
        CHECK(port <= 65535u);
    }
}

// (4) requested 0 keeps OS-ephemeral semantics: one candidate, no scan, and the
// planning helpers alone never move the scan counter.
TEST_CASE(automation_port_scan_zero_is_ephemeral) {
    ScanGuard guard(true);
    const auto plan = automation::automation_port_scan_plan(0u);
    CHECK(plan.first == 0u);
    CHECK(plan.last == 0u);
    CHECK(plan.attempts == 1u);
    CHECK(!plan.wrapped_stop);

    const auto candidates = automation::automation_port_candidates(0u);
    REQUIRE(candidates.size() == 1u);
    CHECK(candidates[0] == 0u);

    const auto stats = automation::automation_port_scan_stats();
    CHECK(stats.scans == 0u);
    CHECK(stats.bind_attempts == 0u);
    CHECK(stats.fallbacks == 0u);
    CHECK(stats.total_failures == 0u);
}

// (5) The failure diagnostic names the whole tried range and says "cannot listen".
TEST_CASE(automation_port_scan_error_names_range) {
    ScanGuard guard(false);
    const auto high = automation::format_automation_port_scan_error(
        automation::automation_port_scan_plan(65530u));
    CHECK(high.find("cannot listen") != std::string::npos);
    CHECK(high.find("65530") != std::string::npos);
    CHECK(high.find("65535") != std::string::npos);

    const auto low =
        automation::format_automation_port_scan_error(automation::automation_port_scan_plan(60000u));
    CHECK(low.find("cannot listen") != std::string::npos);
    CHECK(low.find("60000") != std::string::npos);
    CHECK(low.find("60015") != std::string::npos);
}

// (6) Reset / attempt / fallback / failure accounting stays stable across
// repeated plans and gate toggles; only the note_* functions mutate counters.
TEST_CASE(automation_port_scan_stats_accounting) {
    ScanGuard guard(true);
    automation::reset_automation_port_scan_stats();

    (void)automation::automation_port_scan_plan(60000u);
    (void)automation::automation_port_candidates(65530u);
    CHECK(automation::automation_port_scan_stats().scans == 0u);

    automation::note_port_scan_attempt();
    automation::note_port_scan_attempt();
    automation::note_port_scan_fallback();
    automation::note_port_scan_failure();
    auto stats = automation::automation_port_scan_stats();
    CHECK(stats.scans == 2u);
    CHECK(stats.bind_attempts == 2u);
    CHECK(stats.fallbacks == 1u);
    CHECK(stats.total_failures == 1u);

    automation::set_automation_port_scan_enabled(false);
    automation::set_automation_port_scan_enabled(true);
    stats = automation::automation_port_scan_stats();
    CHECK(stats.scans == 2u);
    CHECK(stats.bind_attempts == 2u);

    (void)automation::automation_port_scan_plan(0u);
    automation::note_port_scan_attempt();
    automation::note_port_scan_fallback();
    stats = automation::automation_port_scan_stats();
    CHECK(stats.scans == 3u);
    CHECK(stats.bind_attempts == 3u);
    CHECK(stats.fallbacks == 2u);
    CHECK(stats.total_failures == 1u);

    automation::reset_automation_port_scan_stats();
    stats = automation::automation_port_scan_stats();
    CHECK(stats.scans == 0u);
    CHECK(stats.bind_attempts == 0u);
    CHECK(stats.fallbacks == 0u);
    CHECK(stats.total_failures == 0u);
}
