#pragma once

#include "whale/core/Config.h"
#include "whale/fuzz/Corpus.h"
#include "whale/fuzz/Rng.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::fuzz {

enum class Outcome {
    Rejected,    // The parser rejected the input as malformed. Expected.
    Accepted,    // The parser accepted the input.
    HarnessError // The harness could not set up or verify the case.
};

struct Seed {
    std::string label;
    std::vector<u8> bytes;
    std::vector<Site> sites;
    // Negative seeds encode a previously fixed bug: they must be rejected
    // cleanly, not accepted merely because the parser survived them.
    bool expect_rejected = false;
};

struct RunContext {
    std::filesystem::path work_dir;
};

struct Target {
    std::string name;
    std::string description;
    bool available = true;
    std::string unavailable_reason;

    // Per-target ceiling. A mutation that grows beyond this is truncated.
    usize max_input = 64u * 1024u;

    std::vector<Seed> seeds;

    Outcome (*run)(std::span<const u8>, const RunContext&, std::string*) = nullptr;
    std::vector<u8> (*random_case)(Rng&, usize) = nullptr;
};

// Builds the available targets and their generated seeds. No files under
// resources/ or assets/ are read: every seed is constructed in memory.
[[nodiscard]] std::vector<Target> make_targets();

[[nodiscard]] const Target* find_target(const std::vector<Target>& targets, std::string_view name);

} // namespace whale::fuzz
