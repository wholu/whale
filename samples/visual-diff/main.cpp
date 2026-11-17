// Image-level perceptual gate for the reference frames described in
// It compares a golden PNG against a capture,
// optionally measures flicker across three consecutive frames, prints the
// numbers, writes a machine-readable JSON report, and exits non-zero when the
// strict (same-GPU) or tolerant (cross-GPU) threshold column fails.

#include "whale/golden/Image.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

struct Gate {
    const char* mode = "strict";
    double max_mae = 0.010;
    double min_ssim = 0.985;
    double max_ghost_ratio = 0.005;
    double max_flicker = 0.002;
};

struct Options {
    std::filesystem::path golden;
    std::filesystem::path actual;
    std::filesystem::path json;
    std::filesystem::path diff;
    std::vector<std::filesystem::path> flicker_frames;
    bool cross_gpu = false;
    bool help = false;
    std::string error;
};

constexpr double kTolerantMaxMae = 0.030;
constexpr double kTolerantMinSsim = 0.950;

bool parse_double(const char* text, double& value) {
    char* end = nullptr;
    const double parsed = std::strtod(text, &end);
    if (end == text || end == nullptr || *end != '\0' || !std::isfinite(parsed)) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_u32(const char* text, unsigned& value) {
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(text, &end, 10);
    if (end == text || end == nullptr || *end != '\0') {
        return false;
    }
    value = static_cast<unsigned>(parsed);
    return true;
}

Options parse_options(int argc, char** argv, Gate& gate, whale::golden::CompareOptions& compare) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const char* argument = argv[index];
        const auto next = [&](const char* name) -> const char* {
            if (index + 1 >= argc) {
                options.error = std::string(name) + " requires a value";
                return nullptr;
            }
            return argv[++index];
        };

        if (std::strcmp(argument, "--help") == 0 || std::strcmp(argument, "-h") == 0) {
            options.help = true;
        } else if (std::strcmp(argument, "--json") == 0) {
            const char* value = next("--json");
            if (value == nullptr) {
                return options;
            }
            options.json = value;
        } else if (std::strcmp(argument, "--diff") == 0) {
            const char* value = next("--diff");
            if (value == nullptr) {
                return options;
            }
            options.diff = value;
        } else if (std::strcmp(argument, "--flicker") == 0) {
            for (int frame = 0; frame < 3; ++frame) {
                const char* value = next("--flicker");
                if (value == nullptr) {
                    options.error = "--flicker requires three consecutive PNG paths";
                    return options;
                }
                options.flicker_frames.emplace_back(value);
            }
        } else if (std::strcmp(argument, "--cross-gpu") == 0) {
            options.cross_gpu = true;
        } else if (std::strcmp(argument, "--max-mae") == 0) {
            const char* value = next("--max-mae");
            if (value == nullptr || !parse_double(value, gate.max_mae)) {
                options.error = "--max-mae requires a finite number";
                return options;
            }
        } else if (std::strcmp(argument, "--min-ssim") == 0) {
            const char* value = next("--min-ssim");
            if (value == nullptr || !parse_double(value, gate.min_ssim)) {
                options.error = "--min-ssim requires a finite number";
                return options;
            }
        } else if (std::strcmp(argument, "--max-ghost") == 0) {
            const char* value = next("--max-ghost");
            if (value == nullptr || !parse_double(value, gate.max_ghost_ratio)) {
                options.error = "--max-ghost requires a finite fraction";
                return options;
            }
        } else if (std::strcmp(argument, "--max-flicker") == 0) {
            const char* value = next("--max-flicker");
            if (value == nullptr || !parse_double(value, gate.max_flicker)) {
                options.error = "--max-flicker requires a finite number";
                return options;
            }
        } else if (std::strcmp(argument, "--ghost-threshold") == 0) {
            const char* value = next("--ghost-threshold");
            if (value == nullptr || !parse_double(value, compare.ghost_threshold) ||
                compare.ghost_threshold <= 0.0) {
                options.error = "--ghost-threshold requires a finite positive multiplier";
                return options;
            }
        } else if (std::strcmp(argument, "--channel-tolerance") == 0) {
            const char* value = next("--channel-tolerance");
            unsigned parsed = 0;
            if (value == nullptr || !parse_u32(value, parsed)) {
                options.error = "--channel-tolerance requires an integer";
                return options;
            }
            compare.channel_tolerance = parsed;
        } else if (std::strcmp(argument, "--window") == 0) {
            const char* value = next("--window");
            unsigned parsed = 0;
            if (value == nullptr || !parse_u32(value, parsed) || parsed == 0) {
                options.error = "--window requires a positive integer";
                return options;
            }
            compare.window_size = parsed;
        } else if (argument[0] == '-') {
            options.error = std::string("unknown option '") + argument + "'";
            return options;
        } else if (options.golden.empty()) {
            options.golden = argument;
        } else if (options.actual.empty()) {
            options.actual = argument;
        } else {
            options.error = std::string("unexpected argument '") + argument + "'";
            return options;
        }
    }

    if (options.cross_gpu) {
        gate.mode = "tolerant";
        gate.max_mae = kTolerantMaxMae;
        gate.min_ssim = kTolerantMinSsim;
    }
    return options;
}

void print_usage() {
    std::fprintf(stderr, "usage: whale_visual_diff <golden.png> <actual.png> [options]\n"
                         "  --flicker f0.png f1.png f2.png   measure three consecutive frames\n"
                         "  --json out.json                  write the metrics and gate result\n"
                         "  --diff out.png                   write the amplified diff image\n"
                         "  --cross-gpu                      use the tolerant cross-GPU thresholds\n"
                         "  --max-mae F --min-ssim F --max-ghost F --max-flicker F\n"
                         "  --ghost-threshold F              ghost limit as a multiple of static MAE\n"
                         "  --channel-tolerance N --window N\n"
                         "exit codes: 0 pass, 1 gate failure, 2 usage or I/O error\n");
}

std::string escape_json(const std::string& text) {
    std::string escaped;
    escaped.reserve(text.size() + 8);
    for (const char character : text) {
        switch (character) {
        case '\\':
            escaped += "\\\\";
            break;
        case '"':
            escaped += "\\\"";
            break;
        case '\n':
            escaped += "\\n";
            break;
        case '\r':
            escaped += "\\r";
            break;
        case '\t':
            escaped += "\\t";
            break;
        default:
            escaped += character;
            break;
        }
    }
    return escaped;
}

std::string path_text(const std::filesystem::path& path) {
    return path.generic_string();
}

bool write_json(const std::filesystem::path& path, const Options& options, const Gate& gate,
                const whale::golden::CompareOptions& compare, const whale::golden::CompareResult& result,
                bool flicker_measured, double flicker, bool passed) {
    if (path.empty()) {
        return true;
    }
    if (!path.parent_path().empty()) {
        std::error_code code;
        std::filesystem::create_directories(path.parent_path(), code);
        if (code) {
            return false;
        }
    }
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    char numbers[512];
    stream << "{\n";
    stream << "  \"golden\": \"" << escape_json(path_text(options.golden)) << "\",\n";
    stream << "  \"actual\": \"" << escape_json(path_text(options.actual)) << "\",\n";
    std::snprintf(numbers, sizeof(numbers), "  \"width\": %u,\n  \"height\": %u,\n  \"pixel_count\": %llu,\n",
                  result.width, result.height, static_cast<unsigned long long>(result.pixel_count));
    stream << numbers;
    stream << "  \"metrics\": {\n";
    std::snprintf(numbers, sizeof(numbers),
                  "    \"mae\": %.9f,\n    \"ssim\": %.9f,\n    \"ghost_pixels\": %llu,\n"
                  "    \"ghost_ratio\": %.9f,\n",
                  result.mae, result.ssim, static_cast<unsigned long long>(result.ghost_pixels),
                  result.ghost_ratio);
    stream << numbers;
    if (flicker_measured) {
        std::snprintf(numbers, sizeof(numbers), "    \"flicker\": %.9f\n", flicker);
    } else {
        std::snprintf(numbers, sizeof(numbers), "    \"flicker\": null\n");
    }
    stream << numbers;
    stream << "  },\n";
    stream << "  \"thresholds\": {\n";
    std::snprintf(numbers, sizeof(numbers),
                  "    \"mode\": \"%s\",\n    \"max_mae\": %.9f,\n    \"min_ssim\": %.9f,\n"
                  "    \"max_ghost_ratio\": %.9f,\n    \"max_flicker\": %.9f,\n"
                  "    \"ghost_threshold\": %.9f,\n    \"channel_tolerance\": %u,\n"
                  "    \"window_size\": %u\n",
                  gate.mode, gate.max_mae, gate.min_ssim, gate.max_ghost_ratio, gate.max_flicker,
                  compare.ghost_threshold, compare.channel_tolerance, compare.window_size);
    stream << numbers;
    stream << "  },\n";
    stream << "  \"passed\": " << (passed ? "true" : "false") << "\n";
    stream << "}\n";
    return static_cast<bool>(stream);
}

} // namespace

int main(int argc, char** argv) {
    Gate gate;
    whale::golden::CompareOptions compare;
    const Options options = parse_options(argc, argv, gate, compare);

    if (options.help) {
        print_usage();
        return 0;
    }
    if (!options.error.empty()) {
        std::fprintf(stderr, "whale_visual_diff: %s\n", options.error.c_str());
        print_usage();
        return 2;
    }
    if (options.golden.empty() || options.actual.empty()) {
        print_usage();
        return 2;
    }

    whale::golden::Image reference;
    whale::golden::Image actual;
    std::string error;
    if (!whale::golden::load_png(options.golden, reference, &error)) {
        std::fprintf(stderr, "failed to load golden '%s': %s\n", path_text(options.golden).c_str(),
                     error.c_str());
        return 2;
    }
    if (!whale::golden::load_png(options.actual, actual, &error)) {
        std::fprintf(stderr, "failed to load actual '%s': %s\n", path_text(options.actual).c_str(),
                     error.c_str());
        return 2;
    }

    compare.min_ssim = gate.min_ssim;
    compare.max_ghost_ratio = gate.max_ghost_ratio;
    whale::golden::CompareResult result = whale::golden::compare(reference, actual, compare);
    if (result.width == 0) {
        std::fprintf(stderr, "images are empty or have mismatched dimensions (%ux%u vs %ux%u)\n",
                     reference.width, reference.height, actual.width, actual.height);
        return 2;
    }

    bool flicker_measured = false;
    double flicker = 0.0;
    if (!options.flicker_frames.empty()) {
        std::vector<whale::golden::Image> frames;
        frames.reserve(options.flicker_frames.size());
        for (const std::filesystem::path& path : options.flicker_frames) {
            whale::golden::Image frame;
            if (!whale::golden::load_png(path, frame, &error)) {
                std::fprintf(stderr, "failed to load flicker frame '%s': %s\n", path_text(path).c_str(),
                             error.c_str());
                return 2;
            }
            frames.push_back(std::move(frame));
        }
        flicker = whale::golden::flicker_metric(frames);
        if (!std::isfinite(flicker)) {
            std::fprintf(stderr, "flicker frames are empty or have mismatched dimensions\n");
            return 2;
        }
        result.flicker = flicker;
        flicker_measured = true;
    }

    const bool mae_ok = std::isfinite(result.mae) && result.mae <= gate.max_mae;
    const bool ssim_ok = std::isfinite(result.ssim) && result.ssim >= gate.min_ssim;
    const bool ghost_ok = std::isfinite(result.ghost_ratio) && result.ghost_ratio <= gate.max_ghost_ratio;
    const bool flicker_ok = !flicker_measured || (std::isfinite(flicker) && flicker <= gate.max_flicker);
    const bool passed = mae_ok && ssim_ok && ghost_ok && flicker_ok;

    std::printf("visual %s [%s]: %s\n", passed ? "PASS" : "FAIL", gate.mode,
                whale::golden::format_report(result, compare).c_str());
    std::printf("  MAE      %.9f  (max %.9f)  %s\n", result.mae, gate.max_mae, mae_ok ? "ok" : "FAIL");
    std::printf("  SSIM     %.9f  (min %.9f)  %s\n", result.ssim, gate.min_ssim, ssim_ok ? "ok" : "FAIL");
    std::printf("  ghost    %.6f%% (max %.6f%%) %s\n", result.ghost_ratio * 100.0,
                gate.max_ghost_ratio * 100.0, ghost_ok ? "ok" : "FAIL");
    if (flicker_measured) {
        std::printf("  flicker  %.9f  (max %.9f)  %s\n", flicker, gate.max_flicker,
                    flicker_ok ? "ok" : "FAIL");
    } else {
        std::printf("  flicker  not measured (pass --flicker f0 f1 f2)\n");
    }

    if (!options.diff.empty()) {
        std::string diff_error;
        if (!whale::golden::write_diff_png(options.diff, result, &diff_error)) {
            std::fprintf(stderr, "failed to write diff '%s': %s\n", path_text(options.diff).c_str(),
                         diff_error.c_str());
            return 2;
        }
    }
    if (!write_json(options.json, options, gate, compare, result, flicker_measured, flicker, passed)) {
        std::fprintf(stderr, "failed to write JSON '%s'\n", path_text(options.json).c_str());
        return 2;
    }
    return passed ? 0 : 1;
}
