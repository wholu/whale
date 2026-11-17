#include "whale/asset/FileWatcher.h"
#include "whale/asset/Manifest.h"
#include "whale/cooker/Cooker.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void print_usage() {
    std::printf("whale_cook - offline asset cooker (M16b)\n"
                "\n"
                "Usage:\n"
                "  whale_cook --manifest <project.json> --out <cooked-dir> [options]\n"
                "\n"
                "Options:\n"
                "  --manifest, -m <path>   Source manifest (required)\n"
                "  --out, -o <path>        Cooked output directory (required)\n"
                "  --platform <name>       Target platform recorded in the manifest\n"
                "  --profile <name>        Cook profile recorded in the manifest\n"
                "  --force                 Ignore the incremental cache\n"
                "  --no-meshlets           Do not build meshlet data\n"
                "  --no-glint-cards        Do not emit .kcards surface-cache cards\n"
                "  --max-vertices <n>      Reject meshes above n vertices (0 = unlimited)\n"
                "  --lods <n>              LOD levels per mesh, 1..8 (default 3)\n"
                "  --no-lods               Cook a single LOD level\n"
                "  --lod-reduction <n>     Triangle divisor per LOD level (default 2)\n"
                "  --lod-error <f>         Relative simplification error budget (default 0.01)\n"
                "  --texture-format <f>    auto, rgba8, bc7, bc5, astc4x4, astc6x6\n"
                "  --texture-mips <n>      Max mip levels (0 = full chain, default)\n"
                "  --no-texture-mips       Cook only the top mip level\n"
                "  --vtex                  Also emit .kvtex virtual texture products\n"
                "  --vtex-astc             Also emit an ASTC 4x4 .astc.kvtex sibling\n"
                "  --repro                 Cook twice and compare manifest/product digests\n"
                "  --watch                 Recook when the source manifest or an input file changes\n"
                "  --interval <ms>         Watch poll interval (default 250)\n"
                "  --verbose, -v           Print each cooked asset\n"
                "  --help, -h              Show this help\n");
}

struct Arguments {
    whale::cooker::CookOptions options;
    bool repro = false;
    bool watch = false;
    int interval_ms = 250;
    bool help = false;
};

bool parse_arguments(int argc, char** argv, Arguments& arguments, std::string& error) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                error = std::string("missing value for ") + name;
                return {};
            }
            return argv[++index];
        };

        if (argument == "--manifest" || argument == "-m") {
            arguments.options.manifest = value("--manifest");
        } else if (argument == "--out" || argument == "-o") {
            arguments.options.output = value("--out");
        } else if (argument == "--platform") {
            arguments.options.platform = value("--platform");
        } else if (argument == "--profile") {
            arguments.options.profile = value("--profile");
        } else if (argument == "--force") {
            arguments.options.force = true;
        } else if (argument == "--no-meshlets") {
            arguments.options.meshlets = false;
        } else if (argument == "--no-glint-cards") {
            arguments.options.glint_cards = false;
        } else if (argument == "--max-vertices") {
            const std::string text = value("--max-vertices");
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
            if (text.empty() || end == nullptr || *end != '\0' || parsed > 0xFFFFFFFFULL) {
                error = "invalid --max-vertices value";
                return false;
            }
            arguments.options.max_vertices = static_cast<whale::u32>(parsed);
        } else if (argument == "--lods") {
            const std::string text = value("--lods");
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
            if (text.empty() || end == nullptr || *end != '\0' || parsed < 1 ||
                parsed > whale::asset::kCookedMeshMaxLods) {
                error = "invalid --lods value (expected 1..8)";
                return false;
            }
            arguments.options.lods.levels = static_cast<whale::u32>(parsed);
        } else if (argument == "--no-lods") {
            arguments.options.lods.levels = 1;
        } else if (argument == "--lod-reduction") {
            const std::string text = value("--lod-reduction");
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
            if (text.empty() || end == nullptr || *end != '\0' || parsed < 2 || parsed > 16) {
                error = "invalid --lod-reduction value (expected 2..16)";
                return false;
            }
            arguments.options.lods.reduction = static_cast<whale::u32>(parsed);
        } else if (argument == "--lod-error") {
            const std::string text = value("--lod-error");
            char* end = nullptr;
            const double parsed = std::strtod(text.c_str(), &end);
            if (text.empty() || end == nullptr || *end != '\0' || !(parsed >= 0.0 && parsed <= 1.0)) {
                error = "invalid --lod-error value (expected 0..1)";
                return false;
            }
            arguments.options.lods.target_error = static_cast<whale::f32>(parsed);
        } else if (argument == "--texture-format") {
            arguments.options.texture_format = value("--texture-format");
            whale::cooker::TextureFormatChoice choice;
            if (!whale::cooker::parse_texture_format_choice(arguments.options.texture_format, choice)) {
                error = "invalid --texture-format value";
                return false;
            }
        } else if (argument == "--texture-mips") {
            const std::string text = value("--texture-mips");
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
            if (text.empty() || end == nullptr || *end != '\0' ||
                parsed > whale::asset::kCookedTextureMaxMips) {
                error = "invalid --texture-mips value";
                return false;
            }
            arguments.options.texture_mips = static_cast<whale::u32>(parsed);
        } else if (argument == "--no-texture-mips") {
            arguments.options.texture_mips = 1;
        } else if (argument == "--vtex") {
            arguments.options.virtual_textures = true;
        } else if (argument == "--vtex-astc") {
            arguments.options.virtual_textures = true;
            arguments.options.vtex_astc = true;
        } else if (argument == "--repro") {
            arguments.repro = true;
        } else if (argument == "--watch") {
            arguments.watch = true;
        } else if (argument == "--interval") {
            const std::string text = value("--interval");
            char* end = nullptr;
            const long parsed = std::strtol(text.c_str(), &end, 10);
            if (text.empty() || end == nullptr || *end != '\0' || parsed < 10 || parsed > 60000) {
                error = "invalid --interval value (expected 10..60000 milliseconds)";
                return false;
            }
            arguments.interval_ms = static_cast<int>(parsed);
        } else if (argument == "--verbose" || argument == "-v") {
            arguments.options.verbose = true;
        } else if (argument == "--help" || argument == "-h") {
            arguments.help = true;
        } else {
            error = "unknown argument " + std::string(argument);
            return false;
        }
        if (!error.empty()) {
            return false;
        }
    }

    if (arguments.help) {
        return true;
    }
    if (arguments.options.manifest.empty()) {
        error = "--manifest is required";
        return false;
    }
    if (arguments.options.output.empty()) {
        error = "--out is required";
        return false;
    }
    if (arguments.watch && arguments.repro) {
        error = "--watch cannot be combined with --repro";
        return false;
    }
    return true;
}

int report(const whale::cooker::CookResult& result) {
    if (!result.ok) {
        std::fprintf(stderr, "whale_cook: %s\n", result.error.c_str());
        return 1;
    }
    std::printf("cooked %u, skipped %u, assets %zu\n", result.cooked_assets, result.skipped_assets,
                result.assets.size());
    std::printf("manifest hash: %s\n", result.manifest_hash.hex().c_str());
    std::printf("output hash:   %s\n", result.output_hash.hex().c_str());
    return 0;
}

void sleep_ms(int milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

// Watch mode is a development convenience: the cooker remains a one-shot,
// graphics-free tool, and this loop simply reruns it after a quiet period. The
// runtime hot reload path (AssetReloader) watches cooked products instead.
int run_watch(const whale::cooker::CookOptions& options, int interval_ms) {
    const std::filesystem::path manifest_path = std::filesystem::absolute(options.manifest);
    const std::filesystem::path source_root = manifest_path.parent_path();
    const std::filesystem::path cooked_root = std::filesystem::absolute(options.output);

    whale::asset::FileWatcher watcher;

    // Watch the manifest plus every source file the last cooked manifest
    // recorded. This covers glTF buffers and external images that have no
    // separate import step.
    const auto watch_sources = [&](const whale::asset::CookedManifest& cooked) {
        watcher.clear();
        watcher.watch(manifest_path);
        for (const whale::asset::ManifestAsset& asset_info : cooked.assets) {
            if (!asset_info.source.empty()) {
                watcher.watch(source_root / asset_info.source);
            }
            for (const whale::asset::SourceDependency& dependency : asset_info.source_dependencies) {
                watcher.watch(source_root / dependency.path);
            }
        }
        return watcher.watched_count();
    };

    whale::cooker::CookResult result = whale::cooker::cook(options);
    if (report(result) != 0) {
        return 1;
    }

    std::size_t watched = 0;
    whale::asset::CookedManifest cooked;
    std::string load_error;
    if (whale::asset::load_manifest(cooked_root / "manifest.whalebin", cooked, &load_error)) {
        watched = watch_sources(cooked);
    } else {
        watcher.watch(manifest_path);
        watched = watcher.watched_count();
    }
    std::printf("watching %zu source file(s), polling every %d ms (Ctrl+C to stop)\n", watched, interval_ms);

    for (;;) {
        if (watcher.poll().empty()) {
            sleep_ms(interval_ms);
            continue;
        }

        // Coalesce editor save bursts: wait for one quiet interval, bounded so
        // a continuously written file cannot starve the recook forever.
        for (int attempt = 0; attempt < 20; ++attempt) {
            sleep_ms(interval_ms);
            if (watcher.poll().empty()) {
                break;
            }
        }

        std::printf("source change detected, recooking\n");
        result = whale::cooker::cook(options);
        if (report(result) == 0 &&
            whale::asset::load_manifest(cooked_root / "manifest.whalebin", cooked, &load_error)) {
            (void)watch_sources(cooked);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    Arguments arguments;
    std::string error;
    if (!parse_arguments(argc, argv, arguments, error)) {
        std::fprintf(stderr, "whale_cook: %s\n", error.c_str());
        print_usage();
        return 2;
    }
    if (arguments.help) {
        print_usage();
        return 0;
    }

    if (arguments.watch) {
        return run_watch(arguments.options, arguments.interval_ms);
    }

    if (!arguments.repro) {
        return report(whale::cooker::cook(arguments.options));
    }

    const std::filesystem::path first_output = std::filesystem::absolute(arguments.options.output);
    std::filesystem::path second_output = first_output;
    second_output += ".repro";

    arguments.options.force = true;
    arguments.options.output = first_output;
    const whale::cooker::CookResult first = whale::cooker::cook(arguments.options);
    if (!first.ok) {
        std::fprintf(stderr, "whale_cook: repro first pass failed: %s\n", first.error.c_str());
        return 1;
    }

    arguments.options.output = second_output;
    const whale::cooker::CookResult second = whale::cooker::cook(arguments.options);
    if (!second.ok) {
        std::fprintf(stderr, "whale_cook: repro second pass failed: %s\n", second.error.c_str());
        std::error_code code;
        std::filesystem::remove_all(second_output, code);
        return 1;
    }

    std::error_code code;
    std::filesystem::remove_all(second_output, code);

    if (first.manifest_hash != second.manifest_hash || first.output_hash != second.output_hash) {
        std::fprintf(stderr, "whale_cook: repro mismatch\n  manifest: %s vs %s\n  output:   %s vs %s\n",
                     first.manifest_hash.hex().c_str(), second.manifest_hash.hex().c_str(),
                     first.output_hash.hex().c_str(), second.output_hash.hex().c_str());
        return 1;
    }

    std::printf("repro: deterministic\n");
    std::printf("manifest hash: %s\n", first.manifest_hash.hex().c_str());
    std::printf("output hash:   %s\n", first.output_hash.hex().c_str());
    return 0;
}
