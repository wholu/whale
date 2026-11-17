#include "whale/core/Log.h"
#include "whale/fuzz/AllocationLimit.h"
#include "whale/fuzz/CrashHandler.h"
#include "whale/fuzz/Targets.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace whale;
using namespace whale::fuzz;

struct Options {
    std::vector<std::string> target_names;
    u64 iterations = 10000;
    u64 seed = 1;
    std::filesystem::path artifacts = "fuzz-artifacts";
    std::filesystem::path replay;
    usize max_input = 0;
    usize memory_limit_mb = 256;
    usize max_corpus = 256;
    bool save_last = true;
    bool seed_check = true;
    bool fail_fast = false;
    bool verbose = false;
    bool list_targets = false;
    bool help = false;
};

struct TargetState {
    const Target* target = nullptr;
    RunContext context;
    std::vector<std::vector<u8>> corpus_bytes;
    std::vector<std::vector<Site>> corpus_sites;
    std::vector<std::string> corpus_labels;
    std::filesystem::path last_input;
    std::filesystem::path last_metadata;
    std::vector<u8> last_bytes;
    std::string last_mode;
    std::string last_label;
    u64 last_iteration = 0;
    u64 last_case_seed = 0;
    u32 last_operations = 0;
    u64 accepted = 0;
    u64 rejected = 0;
    usize replacement_cursor = 0;
};

void print_usage() {
    std::fprintf(stderr,
                 "whale_fuzz - deterministic corpus fuzzer for whale loaders\n"
                 "\n"
                 "Usage:\n"
                 "  whale_fuzz [options]\n"
                 "  whale_fuzz --target scene --replay path/to/input.bin\n"
                 "\n"
                 "Options:\n"
                 "  --target NAME       scene, input, gltf, cooked-mesh, cooked-manifest, or all\n"
                 "                      (repeatable; comma-separated lists are accepted)\n"
                 "  --iterations N      total cases across selected targets (default 10000)\n"
                 "  --seed N            deterministic corpus seed (default 1)\n"
                 "  --artifacts DIR     output directory for last/crash inputs (default fuzz-artifacts)\n"
                 "  --replay FILE       run one file through the selected target and print the result\n"
                 "  --max-input N       override the per-target input ceiling in bytes\n"
                 "  --memory-limit-mb N process allocation budget (default 256; 0 disables)\n"
                 "  --max-corpus N      accepted corpus cap per target (default 256)\n"
                 "  --no-save-last      skip the post-run last-input snapshot (crash snapshots remain)\n"
                 "  --no-seed-check     skip validating generated seeds at startup\n"
                 "  --fail-fast         stop after the first crash, OOM, or harness error\n"
                 "  --verbose           print each target's seed and progress details\n"
                 "  --list-targets      print target availability and exit\n"
                 "  --help, -h          print this help\n");
}

bool parse_u64(std::string_view text, u64& value) {
    if (text.empty()) {
        return false;
    }
    u64 result = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        const u64 digit = static_cast<u64>(character - '0');
        if (result > (std::numeric_limits<u64>::max() - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    value = result;
    return true;
}

void add_target_names(std::vector<std::string>& names, std::string_view text) {
    usize start = 0;
    while (start <= text.size()) {
        const usize comma = text.find(',', start);
        const usize end = comma == std::string_view::npos ? text.size() : comma;
        const std::string_view part = text.substr(start, end - start);
        if (!part.empty()) {
            names.emplace_back(part);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
}

bool parse_options(int argc, char** argv, Options& options) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value_for = [&](std::string_view name, std::string_view& value) {
            if (argument == name) {
                if (index + 1 >= argc) {
                    std::fprintf(stderr, "whale_fuzz: %s requires a value\n", std::string(name).c_str());
                    return false;
                }
                value = argv[++index];
                return true;
            }
            return false;
        };

        std::string_view value;
        if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--list-targets") {
            options.list_targets = true;
        } else if (argument == "--no-save-last") {
            options.save_last = false;
        } else if (argument == "--no-seed-check") {
            options.seed_check = false;
        } else if (argument == "--fail-fast") {
            options.fail_fast = true;
        } else if (argument == "--verbose") {
            options.verbose = true;
        } else if (value_for("--target", value)) {
            add_target_names(options.target_names, value);
        } else if (value_for("--iterations", value)) {
            if (!parse_u64(value, options.iterations)) {
                std::fprintf(stderr, "whale_fuzz: invalid --iterations value\n");
                return false;
            }
        } else if (value_for("--seed", value)) {
            if (!parse_u64(value, options.seed)) {
                std::fprintf(stderr, "whale_fuzz: invalid --seed value\n");
                return false;
            }
        } else if (value_for("--artifacts", value)) {
            options.artifacts = std::string(value);
        } else if (value_for("--replay", value)) {
            options.replay = std::string(value);
        } else if (value_for("--max-input", value)) {
            u64 parsed = 0;
            if (!parse_u64(value, parsed) || parsed == 0 ||
                parsed > static_cast<u64>(std::numeric_limits<usize>::max())) {
                std::fprintf(stderr, "whale_fuzz: invalid --max-input value\n");
                return false;
            }
            options.max_input = static_cast<usize>(parsed);
        } else if (value_for("--memory-limit-mb", value)) {
            u64 parsed = 0;
            if (!parse_u64(value, parsed) ||
                parsed > static_cast<u64>(std::numeric_limits<usize>::max() / (1024u * 1024u))) {
                std::fprintf(stderr, "whale_fuzz: invalid --memory-limit-mb value\n");
                return false;
            }
            options.memory_limit_mb = static_cast<usize>(parsed);
        } else if (value_for("--max-corpus", value)) {
            u64 parsed = 0;
            if (!parse_u64(value, parsed) || parsed == 0 ||
                parsed > static_cast<u64>(std::numeric_limits<usize>::max())) {
                std::fprintf(stderr, "whale_fuzz: invalid --max-corpus value\n");
                return false;
            }
            options.max_corpus = static_cast<usize>(parsed);
        } else {
            std::fprintf(stderr, "whale_fuzz: unknown argument '%s'\n", std::string(argument).c_str());
            return false;
        }
    }
    return true;
}

u64 string_hash(std::string_view text) {
    u64 hash = 1469598103934665603ull;
    for (const char character : text) {
        hash ^= static_cast<u8>(character);
        hash *= 1099511628211ull;
    }
    return hash;
}

bool write_file(const std::filesystem::path& path, std::span<const u8> bytes, std::string* error) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        *error = "failed to open " + path.string();
        return false;
    }
    if (!bytes.empty()) {
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    if (!stream) {
        *error = "failed to write " + path.string();
        return false;
    }
    return true;
}

bool write_text(const std::filesystem::path& path, std::string_view text, std::string* error) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        *error = "failed to open " + path.string();
        return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream) {
        *error = "failed to write " + path.string();
        return false;
    }
    return true;
}

bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes, std::string* error) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        *error = "failed to open " + path.string();
        return false;
    }
    const std::streampos end = stream.tellg();
    if (end < 0) {
        *error = "failed to size " + path.string();
        return false;
    }
    const auto size = static_cast<u64>(end);
    if (size > 64ull * 1024ull * 1024ull) {
        *error = "replay file is larger than 64 MiB";
        return false;
    }
    bytes.resize(static_cast<usize>(size));
    stream.seekg(0, std::ios::beg);
    if (!bytes.empty()) {
        stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!stream) {
            *error = "failed to read " + path.string();
            return false;
        }
    }
    return true;
}

std::vector<TargetState> select_targets(std::vector<Target>& targets,
                                        const std::vector<std::string>& requested, bool allow_missing) {
    std::vector<TargetState> selected;
    if (requested.empty()) {
        return selected;
    }

    const auto already_selected = [&selected](const Target* target) {
        return std::any_of(selected.begin(), selected.end(),
                           [target](const TargetState& state) { return state.target == target; });
    };

    for (const std::string& name : requested) {
        if (name == "all") {
            for (Target& target : targets) {
                if (!target.available) {
                    if (allow_missing) {
                        std::fprintf(stderr, "whale_fuzz: target '%s' unavailable: %s\n", target.name.c_str(),
                                     target.unavailable_reason.c_str());
                    }
                    continue;
                }
                if (!already_selected(&target)) {
                    TargetState state;
                    state.target = &target;
                    selected.push_back(std::move(state));
                }
            }
            continue;
        }

        const Target* target = find_target(targets, name);
        if (target == nullptr) {
            std::fprintf(stderr, "whale_fuzz: unknown target '%s'\n", name.c_str());
            return {};
        }
        if (!target->available) {
            std::fprintf(stderr, "whale_fuzz: target '%s' unavailable: %s\n", name.c_str(),
                         target->unavailable_reason.c_str());
            return {};
        }
        if (!already_selected(target)) {
            TargetState state;
            state.target = target;
            selected.push_back(std::move(state));
        }
    }
    return selected;
}

void report_finding(const TargetState& state, u64 iteration, u64 case_seed, std::string_view mode,
                    std::span<const u8> bytes, std::string_view message,
                    const std::filesystem::path& artifact_dir) {
    const std::string stem =
        state.target->name + "-" + std::to_string(iteration) + "-" + std::to_string(case_seed);
    const std::filesystem::path input_path = artifact_dir / ("crash-" + stem + ".bin");
    const std::filesystem::path note_path = artifact_dir / ("crash-" + stem + ".txt");

    std::string ignored;
    (void)write_file(input_path, bytes, &ignored);

    std::string note = "target=" + state.target->name + "\niteration=" + std::to_string(iteration) +
                       "\ncase_seed=" + std::to_string(case_seed) + "\nmode=" + std::string(mode) +
                       "\nmessage=" + std::string(message) + "\n";

    std::fprintf(stderr, "whale_fuzz: %s at iteration %llu: %s\n", state.target->name.c_str(),
                 static_cast<unsigned long long>(iteration), std::string(message).c_str());
    std::fprintf(stderr, "  finding input: %s\n", input_path.string().c_str());
    (void)write_text(note_path, note, &ignored);
}

bool run_one(TargetState& state, std::span<const u8> bytes, std::string* error, bool& accepted) {
    accepted = false;
    clear_allocation_limit_hit();
    reset_allocation_peak();
    const Outcome outcome = state.target->run(bytes, state.context, error);
    if (allocation_limit_hit()) {
        *error = "allocation budget exceeded";
        return false;
    }
    if (outcome == Outcome::HarnessError) {
        return false;
    }
    if (outcome == Outcome::Accepted) {
        ++state.accepted;
        accepted = true;
    } else {
        ++state.rejected;
    }
    return true;
}

void add_to_corpus(TargetState& state, const std::vector<u8>& bytes, const std::vector<Site>& sites,
                   std::string_view label, usize max_corpus) {
    if (state.corpus_bytes.size() < max_corpus) {
        state.corpus_bytes.push_back(bytes);
        state.corpus_sites.push_back(sites);
        state.corpus_labels.emplace_back(label);
        return;
    }
    if (state.corpus_bytes.empty()) {
        return;
    }
    const usize slot = state.replacement_cursor % state.corpus_bytes.size();
    state.replacement_cursor = (state.replacement_cursor + 1) % state.corpus_bytes.size();
    state.corpus_bytes[slot] = bytes;
    state.corpus_sites[slot] = sites;
    state.corpus_labels[slot] = std::string(label);
}

std::string make_metadata(const TargetState& state, u64 iteration, u64 case_seed, std::string_view mode,
                          u32 operations, std::string_view label, usize size) {
    std::string text;
    text += "target=" + state.target->name + "\n";
    text += "iteration=" + std::to_string(iteration) + "\n";
    text += "case_seed=" + std::to_string(case_seed) + "\n";
    text += "mode=" + std::string(mode) + "\n";
    text += "mutation_operations=" + std::to_string(operations) + "\n";
    text += "source=" + std::string(label) + "\n";
    text += "size=" + std::to_string(size) + "\n";
    return text;
}

int run_replay(std::vector<TargetState>& states, const Options& options) {
    if (states.size() != 1) {
        std::fprintf(stderr, "whale_fuzz: --replay requires exactly one target\n");
        return 2;
    }
    TargetState& state = states.front();
    const std::filesystem::path work = options.artifacts / "work" / state.target->name;
    std::error_code work_error;
    std::filesystem::create_directories(work, work_error);
    if (work_error) {
        std::fprintf(stderr, "whale_fuzz: cannot create %s: %s\n", work.string().c_str(),
                     work_error.message().c_str());
        return 2;
    }
    state.context.work_dir = work;

    std::vector<u8> bytes;
    std::string error;
    if (!read_file(options.replay, bytes, &error)) {
        std::fprintf(stderr, "whale_fuzz: %s\n", error.c_str());
        return 2;
    }
    set_crash_input(options.replay.string().c_str());
    clear_allocation_limit_hit();
    reset_allocation_peak();
    try {
        const Outcome outcome = state.target->run(bytes, state.context, &error);
        if (allocation_limit_hit()) {
            std::fprintf(stderr, "whale_fuzz: %s: allocation budget exceeded; input: %s\n",
                         state.target->name.c_str(), options.replay.string().c_str());
            return 1;
        }
        if (outcome == Outcome::HarnessError) {
            std::fprintf(stderr, "whale_fuzz: %s: harness error: %s (input: %s)\n", state.target->name.c_str(),
                         error.c_str(), options.replay.string().c_str());
            return 2;
        }
        std::printf("whale_fuzz: %s: %s (%zu bytes, peak allocations %zu bytes)\n", state.target->name.c_str(),
                    outcome == Outcome::Accepted ? "accepted" : "rejected", bytes.size(), allocation_peak());
        return 0;
    } catch (const std::bad_alloc&) {
        std::fprintf(stderr, "whale_fuzz: %s: allocation limit exceeded; input: %s\n",
                     state.target->name.c_str(), options.replay.string().c_str());
        return 1;
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "whale_fuzz: %s: exception: %s; input: %s\n", state.target->name.c_str(),
                     exception.what(), options.replay.string().c_str());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "whale_fuzz: %s: unknown exception; input: %s\n", state.target->name.c_str(),
                     options.replay.string().c_str());
        return 1;
    }
}

int run_fuzz(std::vector<TargetState>& states, const Options& options) {
    usize findings = 0;
    for (TargetState& state : states) {
        const std::filesystem::path work = options.artifacts / "work" / state.target->name;
        std::error_code error_code;
        std::filesystem::create_directories(work, error_code);
        if (error_code) {
            std::fprintf(stderr, "whale_fuzz: cannot create %s: %s\n", work.string().c_str(),
                         error_code.message().c_str());
            return 2;
        }
        state.context.work_dir = work;
        state.last_input = options.artifacts / ("last-" + state.target->name + ".bin");
        state.last_metadata = options.artifacts / ("last-" + state.target->name + ".txt");

        if (options.seed_check) {
            for (const Seed& seed : state.target->seeds) {
                std::string error;
                const Outcome outcome = state.target->run(seed.bytes, state.context, &error);
                const Outcome expected = seed.expect_rejected ? Outcome::Rejected : Outcome::Accepted;
                if (outcome != expected) {
                    std::fprintf(stderr, "whale_fuzz: %s seed '%s' had outcome %d, expected %d: %s\n",
                                 state.target->name.c_str(), seed.label.c_str(), static_cast<int>(outcome),
                                 static_cast<int>(expected), error.c_str());
                    return 2;
                }
            }
        }
        state.corpus_bytes.reserve(state.target->seeds.size() + std::min<usize>(options.max_corpus, 256));
        for (const Seed& seed : state.target->seeds) {
            state.corpus_bytes.push_back(seed.bytes);
            state.corpus_sites.push_back(seed.sites);
            state.corpus_labels.push_back(seed.label);
        }
    }

    if (options.verbose) {
        for (const TargetState& state : states) {
            std::printf("whale_fuzz: %s: %zu seed(s), max input %zu bytes\n", state.target->name.c_str(),
                        state.target->seeds.size(), state.target->max_input);
        }
    }

    for (u64 iteration = 0; iteration < options.iterations; ++iteration) {
        TargetState& state = states[static_cast<usize>(iteration % states.size())];
        const Target* target = state.target;
        const u64 case_seed = Rng::mix(options.seed, Rng::mix(iteration, string_hash(target->name)));
        Rng rng(case_seed);

        std::vector<u8> bytes;
        std::vector<Site> sites;
        std::string mode;
        std::string label;
        u32 operations = 0;

        const usize max_input = options.max_input != 0 ? options.max_input : target->max_input;
        try {
            if (rng.chance(85, 100) && !state.corpus_bytes.empty()) {
                const usize index = rng.below(static_cast<u32>(state.corpus_bytes.size()));
                MutationRecord record;
                bytes = mutate(rng, state.corpus_bytes[index], state.corpus_sites[index], state.corpus_bytes,
                               max_input, &record);
                sites = state.corpus_sites[index];
                operations = record.operations;
                mode = "mutate";
                label = state.corpus_labels[index];
            } else {
                bytes =
                    target->random_case != nullptr ? target->random_case(rng, max_input) : std::vector<u8>{};
                mode = "random";
                label = "random";
            }
        } catch (const std::exception& exception) {
            std::fprintf(stderr, "whale_fuzz: %s: corpus generation failed: %s\n", target->name.c_str(),
                         exception.what());
            return 1;
        }

        if (options.save_last) {
            state.last_bytes = bytes;
            state.last_mode = mode;
            state.last_label = label;
            state.last_iteration = iteration;
            state.last_case_seed = case_seed;
            state.last_operations = operations;
        }
        // Register the live bytes with the signal handler. The only I/O on a
        // fatal signal is this one file, not a per-case rewrite.
        set_crash_payload(bytes.data(), bytes.size(), state.last_input.string().c_str());

        std::string error;
        bool ok = false;
        bool accepted = false;
        try {
            ok = run_one(state, bytes, &error, accepted);
        } catch (const std::bad_alloc&) {
            error = "allocation budget exceeded (std::bad_alloc)";
        } catch (const std::exception& exception) {
            error = std::string("uncaught exception: ") + exception.what();
        } catch (...) {
            error = "unknown uncaught exception";
        }

        if (!ok) {
            ++findings;
            report_finding(state, iteration, case_seed, mode, bytes, error, options.artifacts);
            if (options.fail_fast) {
                return 1;
            }
            continue;
        }

        if (accepted && mode == "mutate" && !bytes.empty()) {
            add_to_corpus(state, bytes, sites, label, options.max_corpus);
        }
        if (options.verbose && (iteration % 1000) == 0) {
            std::printf("whale_fuzz: %s: iteration %llu accepted=%llu rejected=%llu\n", target->name.c_str(),
                        static_cast<unsigned long long>(iteration),
                        static_cast<unsigned long long>(state.accepted),
                        static_cast<unsigned long long>(state.rejected));
        }
    }

    for (const TargetState& state : states) {
        if (options.save_last) {
            std::string error;
            if (!write_file(state.last_input, state.last_bytes, &error)) {
                std::fprintf(stderr, "whale_fuzz: %s\n", error.c_str());
                return 2;
            }
            const std::string metadata =
                make_metadata(state, state.last_iteration, state.last_case_seed, state.last_mode,
                              state.last_operations, state.last_label, state.last_bytes.size());
            if (!write_text(state.last_metadata, metadata, &error)) {
                std::fprintf(stderr, "whale_fuzz: %s\n", error.c_str());
                return 2;
            }
        }
        std::printf("whale_fuzz: %s: accepted=%llu rejected=%llu findings=%zu\n", state.target->name.c_str(),
                    static_cast<unsigned long long>(state.accepted),
                    static_cast<unsigned long long>(state.rejected), findings);
    }
    if (findings == 0) {
        std::printf("whale_fuzz: no crashes or allocation-limit violations; seed=%llu iterations=%llu\n",
                    static_cast<unsigned long long>(options.seed),
                    static_cast<unsigned long long>(options.iterations));
        return 0;
    }
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        print_usage();
        return 2;
    }
    if (options.help) {
        print_usage();
        return 0;
    }
    if (options.target_names.empty()) {
        options.target_names.push_back("all");
    }

    log_set_level(LogLevel::Error);

    std::vector<Target> targets;
    try {
        targets = make_targets();
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "whale_fuzz: failed to generate seeds: %s\n", exception.what());
        return 2;
    }

    if (options.list_targets) {
        for (const Target& target : targets) {
            std::printf("%s\t%s\t%s\n", target.name.c_str(), target.available ? "available" : "unavailable",
                        target.available ? target.description.c_str() : target.unavailable_reason.c_str());
        }
        return 0;
    }

    std::vector<TargetState> states =
        select_targets(targets, options.target_names,
                       options.target_names.size() == 1 && options.target_names.front() == "all");
    if (states.empty()) {
        std::fprintf(stderr, "whale_fuzz: no runnable targets selected\n");
        return 2;
    }

    std::error_code error_code;
    std::filesystem::create_directories(options.artifacts, error_code);
    if (error_code) {
        std::fprintf(stderr, "whale_fuzz: cannot create artifacts directory %s: %s\n",
                     options.artifacts.string().c_str(), error_code.message().c_str());
        return 2;
    }
    std::filesystem::create_directories(options.artifacts / "work", error_code);
    if (error_code) {
        std::fprintf(stderr, "whale_fuzz: cannot create %s: %s\n",
                     (options.artifacts / "work").string().c_str(), error_code.message().c_str());
        return 2;
    }

    install_crash_handler();
    set_allocation_limit(options.memory_limit_mb * 1024u * 1024u);

    if (!options.replay.empty()) {
        return run_replay(states, options);
    }
    return run_fuzz(states, options);
}
