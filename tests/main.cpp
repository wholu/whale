#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "test_framework.h"

namespace {

#if defined(_MSC_VER)
// The MSVC CRT marks std::getenv deprecated and the tests compile with /W4 plus
// -Werror. _dupenv_s is the supported replacement.
std::string environment_value(const char* name) {
    char* buffer = nullptr;
    size_t size = 0;
    std::string value;
    if (_dupenv_s(&buffer, &size, name) == 0 && buffer != nullptr) {
        value = buffer;
    }
    std::free(buffer);
    return value;
}
#endif

// Accepts the spellings used by CMake, CI and shell users. Anything else leaves
// the build default untouched.
bool parse_gate_value(const char* value, bool& out) {
    if (value == nullptr) {
        return false;
    }
    if (std::strcmp(value, "1") == 0 || std::strcmp(value, "ON") == 0 ||
        std::strcmp(value, "on") == 0 || std::strcmp(value, "true") == 0 ||
        std::strcmp(value, "TRUE") == 0 || std::strcmp(value, "yes") == 0) {
        out = true;
        return true;
    }
    if (std::strcmp(value, "0") == 0 || std::strcmp(value, "OFF") == 0 ||
        std::strcmp(value, "off") == 0 || std::strcmp(value, "false") == 0 ||
        std::strcmp(value, "FALSE") == 0 || std::strcmp(value, "no") == 0) {
        out = false;
        return true;
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
#if defined(_MSC_VER)
    // A failed debug-CRT assertion must print to stderr and abort, not open a
    // modal dialog that leaves an unattended suite waiting for input.
    _set_error_mode(_OUT_TO_STDERR);
#endif
    const char* filter = nullptr;
    // `--list` prints `name<TAB>file` for every registered case and exits. A driver script
    // uses it to map a failure to the area it came from, without a second source of truth
    // that could drift from the registry.
    bool list_cases = false;
    // `--filter-file <path>` runs exactly the cases named in the file, one per line. Area
    // reruns need an exact set; substring filters overlap areas.
    const char* filter_file = nullptr;
    bool perf_override = false;
    bool have_perf_override = false;

    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--update-golden") == 0) {
            test::update_golden() = true;
        } else if (std::strcmp(argv[index], "--filter") == 0 && index + 1 < argc) {
            filter = argv[++index];
        } else if (std::strcmp(argv[index], "--list") == 0) {
            list_cases = true;
        } else if (std::strcmp(argv[index], "--filter-file") == 0 && index + 1 < argc) {
            filter_file = argv[++index];
        } else if (std::strcmp(argv[index], "--perf") == 0) {
            perf_override = true;
            have_perf_override = true;
        } else if (std::strcmp(argv[index], "--no-perf") == 0) {
            perf_override = false;
            have_perf_override = true;
        }
    }

    // Environment first, then the command line: an explicit flag wins over a
    // shell-wide default.
    bool env_perf = false;
    bool have_env = false;
#if defined(_MSC_VER)
    const std::string perf_environment = environment_value("WHALE_PERF_TESTS");
    if (!perf_environment.empty()) {
        if (parse_gate_value(perf_environment.c_str(), env_perf)) {
            have_env = true;
        } else {
            std::fprintf(stderr, "warning: ignoring WHALE_PERF_TESTS=%s (expected 0/1)\n",
                         perf_environment.c_str());
        }
    }
#else
    const char* perf_environment = std::getenv("WHALE_PERF_TESTS");
    if (perf_environment != nullptr) {
        if (parse_gate_value(perf_environment, env_perf)) {
            have_env = true;
        } else {
            std::fprintf(stderr, "warning: ignoring WHALE_PERF_TESTS=%s (expected 0/1)\n",
                         perf_environment);
        }
    }
#endif
    if (have_env) {
        test::perf_enabled() = env_perf;
    }
    if (have_perf_override) {
        test::perf_enabled() = perf_override;
    }

    const char* gate_state = test::perf_enabled()
                                 ? "on (wall-clock budgets are asserted)"
                                 : "off (wall-clock budgets are skipped)";
    std::printf("perf gate: %s\n", gate_state);

    bool require_gpu = false;
    bool have_require_gpu = false;
#if defined(_MSC_VER)
    const std::string require_environment = environment_value("WHALE_REQUIRE_GPU");
    if (!require_environment.empty()) {
        have_require_gpu = parse_gate_value(require_environment.c_str(), require_gpu);
        if (!have_require_gpu) {
            std::fprintf(stderr, "warning: ignoring WHALE_REQUIRE_GPU=%s (expected 0/1)\n",
                         require_environment.c_str());
        }
    }
#else
    const char* require_environment = std::getenv("WHALE_REQUIRE_GPU");
    if (require_environment != nullptr) {
        have_require_gpu = parse_gate_value(require_environment, require_gpu);
        if (!have_require_gpu) {
            std::fprintf(stderr, "warning: ignoring WHALE_REQUIRE_GPU=%s (expected 0/1)\n",
                         require_environment);
        }
    }
#endif

    if (list_cases) {
        for (const test::TestCase& test_case : test::registry()) {
            std::printf("%s\t%s\n", test_case.name, test_case.file);
        }
        return 0;
    }

    // An unreadable list is a hard error: silently running nothing would look like a green
    // area rerun, which is exactly the failure mode the list exists to remove.
    std::unordered_set<std::string> only;
    if (filter_file != nullptr) {
        std::ifstream list(filter_file);
        if (!list) {
            std::fprintf(stderr, "error: cannot read --filter-file '%s'\n", filter_file);
            return 2;
        }
        std::string line;
        while (std::getline(list, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (!line.empty()) {
                only.insert(line);
            }
        }
        if (only.empty()) {
            std::fprintf(stderr, "error: --filter-file '%s' names no cases\n", filter_file);
            return 2;
        }
    }

    int executed = 0;

    for (const test::TestCase& test_case : test::registry()) {
        if (filter != nullptr && std::strstr(test_case.name, filter) == nullptr) {
            continue;
        }
        if (filter_file != nullptr && only.find(test_case.name) == only.end()) {
            continue;
        }
        std::printf("[ RUN  ] %s\n", test_case.name);
        std::fflush(stdout);
        try {
            test_case.function();
        } catch (const std::exception& exception) {
            std::printf("    FAIL uncaught exception: %s\n", exception.what());
            ++test::failure_count();
        } catch (...) {
            std::printf("    FAIL uncaught unknown exception\n");
            ++test::failure_count();
        }
        ++executed;
    }

    // A name in the list that no longer exists must not read as a green area: a renamed case
    // would silently drop out of the rerun and the driver script would report the area clean.
    if (filter_file != nullptr && static_cast<size_t>(executed) != only.size()) {
        std::fprintf(stderr, "error: %d of %zu case name(s) in '%s' are not registered\n",
                     static_cast<int>(only.size()) - executed, only.size(), filter_file);
        return 2;
    }

    const int failures = test::failure_count();
    const int skipped = test::skipped_count();
    const int gpu_skipped = test::gpu_skipped_count();
    std::printf("\n%d test(s) executed, %d failure(s), %d skipped (%d GPU)\n", executed, failures,
                skipped, gpu_skipped);
    if (have_require_gpu && require_gpu && gpu_skipped > 0) {
        std::printf("WHALE_REQUIRE_GPU is set but %d GPU test(s) skipped\n", gpu_skipped);
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
