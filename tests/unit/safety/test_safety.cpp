// Tests for the Rust safety seam. They prove the ABI the bridge uses is the
// version the C++ side expects, that a bad input is reported as a status code
// rather than a crash, and that the two paths agree when both are available.
//
// The tests branch on safety::bridge_available() rather than on a build-time
// macro, so the same file exercises both the ON and the OFF configuration.
#include "whale/core/Log.h"
#include "whale/safety/Safety.h"

#include "test_framework.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// The ABI calls are compile-time guarded (they need the linked symbols), while
// the audit paths are runtime-guarded: the same file exercises the ON build's
// real assertions and the OFF build's honest degradation.
#if defined(WHALE_BUILD_RUST_SAFETY) && WHALE_BUILD_RUST_SAFETY
extern "C" {
#include "whale_safety_abi.h"
}
#define WHALE_TEST_BRIDGE 1
#else
#define WHALE_TEST_BRIDGE 0
#endif

namespace {

using namespace whale;

// A structurally bogus .whalepak: the auditor and the C++ reader both reject it,
// so the two paths share one expectation without needing a built artifact.
std::vector<u8> spoofed_pak() {
    std::vector<u8> bytes(160, 0);
    const char magic[] = "WHLPAK1."; // wrong magic on purpose
    std::copy(magic, magic + 8, bytes.begin());
    return bytes;
}

bool write_temp(const std::string& name, const std::vector<u8>& bytes, std::string& out_path) {
    const std::string path = "safety_probe_" + name;
    std::ofstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    out_path = path;
    return true;
}

} // namespace

TEST_CASE(safety_abi_version_matches_the_cpp_header) {
    if (!safety::bridge_available()) {
        // The opt-out build must stay honest: no leaf, no bridge.
        CHECK(!safety::bridge_available());
        safety::Report report;
        std::string path;
        REQUIRE(write_temp("unused.whalepak", spoofed_pak(), path));
        const bool ran = safety::audit_bridge(path, 4u, report);
        CHECK(!ran);
        CHECK(!report.reached_rust);
        std::remove(path.c_str());
        return;
    }

    // The version the Rust leaf reports must equal the header's constant, and
    // the struct size the Rust side reports must equal sizeof here. A mismatch
    // is an ABI break, not a warning.
    CHECK(safety::bridge_available());
#if WHALE_TEST_BRIDGE
    CHECK(whale_safety_abi_version() == WHALE_SAFETY_ABI_VERSION);
    CHECK(whale_safety_report_size() == sizeof(WhaleSafetyReport));
#endif
}

TEST_CASE(safety_bridge_reports_invalid_instead_of_crashing) {
    std::string path;
    REQUIRE(write_temp("pak.whalepak", spoofed_pak(), path));
    safety::Report report;
    const bool ran = safety::audit_bridge(path, 4u, report);
    if (!safety::bridge_available()) {
        CHECK(!ran);
        CHECK(!report.reached_rust);
        std::remove(path.c_str());
        return;
    }

    CHECK(report.reached_rust);
    // The leaf answers invalid (or IO) through a status code; it never crashes,
    // which is what the panic catch at the boundary is for.
    CHECK(report.status == safety::Status::Invalid || report.status == safety::Status::IoError);
    std::remove(path.c_str());
}

TEST_CASE(safety_process_boundary_degrades_when_the_binary_is_absent) {
    // The process path is opt-in by pointing it at the built auditor; without
    // one it must report not-available rather than pretend.
    safety::set_auditor_path("");
    CHECK(!safety::process_available());
    safety::Report report;
    const bool ran = safety::audit_process("build/cooked.whalepak", report);
    CHECK(!ran);
    CHECK(!report.reached_rust);
}

TEST_CASE(safety_differential_runs_both_paths_when_available) {
    std::string path;
    REQUIRE(write_temp("diff.whalepak", spoofed_pak(), path));
    bool both_ran = false;
    std::string disagreement;
    safety::Report report;
    const bool valid = safety::differential_audit(path, 4u, report, both_ran, disagreement);
    if (both_ran) {
        // Both paths answered: they must agree, and the invalid verdict must be
        // shared, because the C++ reader rejects this header too.
        CHECK(disagreement.empty());
        CHECK(!valid);
    } else {
        // At most one path is available in this configuration; the audit either
        // ran through it or honestly reported nothing, but never invented one.
        CHECK(!valid);
    }
    std::remove(path.c_str());
}

// Resolves an artifact that exists relative to the current directory (the
// test binary runs from the build tree) or under a build/ prefix, so the same
// case works from a build directory and from the repo root.
std::string resolve_artifact(const std::string& relative) {
    std::vector<std::string> candidates = {relative};
    // "build/<build-tree>/rest" also resolves as "rest" when the test runs from
    // inside that build tree.
    const std::size_t first = relative.find('/');
    if (relative.compare(0, 5, "build") == 0 && first != std::string::npos) {
        const std::size_t second = relative.find('/', first + 1);
        if (second != std::string::npos) {
            candidates.push_back(relative.substr(second + 1));
        }
    }
    for (const std::string& path : candidates) {
        if (std::filesystem::exists(path)) {
            return path;
        }
    }
    return {};
}

// The same question on real cooked artifacts: when a build dir has them and the
// auditor binary is reachable, the two paths must agree on every one of them,
// including the delta pair whose second layer cannot be content-verified
// without the base (a documented difference, so only the verdict is compared).
TEST_CASE(safety_differential_agrees_on_real_cooked_artifacts) {
    // Point the process path at the auditor binary this build produced; without
    // one the case stays honest and only the bridge is compared.
    for (const char* auditor :
         {"bin/whale_asset_audit.exe", "build/windows-x64/bin/whale_asset_audit.exe"}) {
        if (std::filesystem::exists(auditor)) {
            safety::set_auditor_path(auditor);
            break;
        }
    }
    const char* candidates[][2] = {
        {"build/windows-x64/pak-test/m16.whalepak", "pak"},
        {"build/windows-x64/pak-p2/base.whalepak", "pak"},
        {"build/windows-x64/pak-p2/patch.whalepak", "pak"},
        {"build/windows-x64/cook-test/meshes/cube.kmesh", "mesh"},
        {"build/windows-x64/cook-texture-test/textures/checker_rgba.ktex", "texture"},
    };

    u32 compared = 0;
    u32 both_agreed = 0; // both paths answered and agreed
    u32 single_path = 0; // only one of the two paths existed in this build
    u32 no_path = 0;     // neither path existed: nothing to compare
    u32 disagreements = 0; // both answered and disagreed: the real failure
    for (const auto& candidate : candidates) {
        const std::string path = resolve_artifact(candidate[0]);
        const std::string kind = candidate[1];
        if (path.empty()) {
            continue;
        }
        const u32 format = kind == "mesh" ? 0u : kind == "texture" ? 1u : 4u;
        ++compared;

        bool both_ran = false;
        std::string disagreement;
        safety::Report report;
        // The return value is not the verdict here: what the case asserts is
        // that the two paths agree, which the disagreement string records.
        (void)safety::differential_audit(path, format, report, both_ran, disagreement);
        if (!disagreement.empty()) {
            ++disagreements;
            continue;
        }
        if (both_ran) {
            ++both_agreed;
            continue;
        }
        if (report.reached_rust) {
            ++single_path;
        } else {
            ++no_path;
        }
    }

    if (compared == 0) {
        // No built artifacts in this environment (the headless CI lane): the
        // case is honest about not running rather than failing.
        WHALE_LOG_INFO("safety", "no cooked artifacts found; differential case skipped");
        return;
    }
    // The invariant that matters: no artifact on which both paths answered was
    // left disagreeing. A configuration that wired only one path is allowed -
    // that is what the OFF build looks like - and it must not be dressed up.
    CHECK(disagreements == 0);
    CHECK(both_agreed + single_path + no_path + disagreements == compared);
    WHALE_LOG_INFO("safety", "differential: {} compared, {} agreed, {} single-path, {} no-path",
                 compared, both_agreed, single_path, no_path);
}

