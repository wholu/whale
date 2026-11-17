#include "whale/asset/LayeredPak.h"
#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/asset/Patch.h"
#include "whale/core/AtomicFile.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

using namespace whale;

void print_usage() {
    std::printf("whale_pak - WHLPAK archive and patch tool\n"
                "\n"
                "Usage:\n"
                "  whale_pak pack --input <dir> --output <file.whalepak> [options]\n"
                "  whale_pak patch --base <file.whalepak> --input <dir> --output <file.whalepak>\n"
                "                --manifest-out <file.whalebin> [options]\n"
                "  whale_pak list <file.whalepak>\n"
                "  whale_pak extract <file.whalepak> --output <dir> [--path <packed-path>]\n"
                "  whale_pak verify <file.whalepak> [--layer <lower.whalepak>]...\n"
                "\n"
                "Pack options:\n"
                "  --manifest <manifest.whalebin>  Use product IDs/kinds/sub-IDs from a cooked manifest\n"
                "  --compress                    Compress entries with zstd when it shrinks them\n"
                "  --align <n>                   Entry alignment (power of two, default 16)\n"
                "  --repro                       Build twice and compare the complete image\n"
                "  --help, -h                    Show this help\n"
                "\n"
                "Patch options:\n"
                "  --layer <file.whalepak>         Previously applied patch pak (repeatable, in order)\n"
                "  --parent-manifest <file>      Manifest for each --layer (repeatable, in order)\n"
                "  --removed <packed-path>       Remove a product even without a new manifest\n"
                "  --package <name>              Override the chain package name\n"
                "  --platform <name>             Override the chain platform name\n"
                "  --no-delta                    Store changed products complete instead of WHALED\n"
                "  --zstd-level <n>              zstd level 1..19 (default 3)\n"
                "  --align <n>                   Entry alignment (default 16)\n"
                "  --compress                    Compress complete entries with zstd\n"
                "  --repro                       Build twice and compare pak and manifest\n"
                "\n"
                "verify resolves delta entries through the --layer paks before the\n"
                "file being verified.\n");
}

void set_error(std::string& error, std::string message) {
    error = std::move(message);
}

bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes, std::string& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }
    return true;
}

bool write_file_atomic(const std::filesystem::path& path, std::span<const u8> bytes, std::string& error) {
    return whale::core::write_file_atomic(path, bytes, &error);
}

[[nodiscard]] const char* codec_name(asset::PakCodec codec) {
    switch (codec) {
    case asset::PakCodec::None:
        return "none";
    case asset::PakCodec::Zstd:
        return "zstd";
    case asset::PakCodec::ZstdDelta:
        return "delta";
    }
    return "unknown";
}

struct PackArguments {
    std::filesystem::path input;
    std::filesystem::path output;
    std::filesystem::path manifest;
    asset::PakBuildOptions options;
    bool compress = false;
    bool repro = false;
    bool help = false;
};

struct ExtractArguments {
    std::filesystem::path pak;
    std::filesystem::path output;
    std::string path;
    bool help = false;
};

struct PatchArguments {
    std::filesystem::path base;
    std::vector<std::filesystem::path> layers;
    std::vector<std::filesystem::path> parents;
    std::filesystem::path input;
    std::filesystem::path output;
    std::filesystem::path manifest_out;
    std::vector<std::string> removals;
    std::string package;
    std::string platform;
    asset::PatchBuildOptions options;
    bool repro = false;
    bool help = false;
};

struct VerifyArguments {
    std::filesystem::path pak;
    std::vector<std::filesystem::path> layers;
    bool help = false;
};

bool parse_u32(const std::string& text, u32& value) {
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (text.empty() || end == nullptr || *end != '\0' || parsed > 0xFFFFFFFFULL) {
        return false;
    }
    value = static_cast<u32>(parsed);
    return true;
}

bool valid_alignment(u32 value) {
    return value != 0 && (value & (value - 1)) == 0 && value <= asset::kPakMaxAlignment;
}

bool parse_pack(int argc, char** argv, PackArguments& arguments, std::string& error) {
    for (int index = 2; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                set_error(error, std::string("missing value for ") + name);
                return {};
            }
            return argv[++index];
        };
        if (argument == "--input" || argument == "-i") {
            arguments.input = value("--input");
        } else if (argument == "--output" || argument == "-o") {
            arguments.output = value("--output");
        } else if (argument == "--manifest" || argument == "-m") {
            arguments.manifest = value("--manifest");
        } else if (argument == "--compress") {
            arguments.compress = true;
        } else if (argument == "--repro") {
            arguments.repro = true;
        } else if (argument == "--align") {
            const std::string text = value("--align");
            if (!parse_u32(text, arguments.options.alignment) ||
                !valid_alignment(arguments.options.alignment)) {
                set_error(error, "invalid --align value");
                return false;
            }
        } else if (argument == "--help" || argument == "-h") {
            arguments.help = true;
        } else {
            set_error(error, "unknown argument " + std::string(argument));
            return false;
        }
        if (!error.empty()) {
            return false;
        }
    }
    if (arguments.help) {
        return true;
    }
    if (arguments.input.empty()) {
        set_error(error, "--input is required");
        return false;
    }
    if (arguments.output.empty()) {
        set_error(error, "--output is required");
        return false;
    }
    return true;
}

bool load_manifest_products(
    const std::filesystem::path& path,
    std::map<std::string, std::tuple<asset::AssetId, asset::ProductKind, u32>>& products,
    std::set<std::string>& missing, std::string& error) {
    asset::CookedManifest manifest;
    if (!asset::load_manifest(path, manifest, &error)) {
        return false;
    }
    for (const asset::ManifestAsset& source : manifest.assets) {
        for (const asset::ProductInfo& product : source.products) {
            const std::string normalized = asset::normalize_pak_path(product.path);
            if (normalized.empty()) {
                set_error(error, "manifest product path is invalid: " + product.path);
                return false;
            }
            if (!products.emplace(normalized, std::make_tuple(source.id, product.kind, product.sub)).second) {
                set_error(error, "manifest contains a duplicate product path: " + normalized);
                return false;
            }
            missing.insert(normalized);
        }
    }
    return true;
}

int run_pack(const PackArguments& arguments) {
    std::string error;
    std::error_code code;
    if (!std::filesystem::is_directory(arguments.input, code)) {
        std::fprintf(stderr, "whale_pak: %s is not a directory\n", arguments.input.string().c_str());
        return 1;
    }

    std::map<std::string, std::tuple<asset::AssetId, asset::ProductKind, u32>> manifest_products;
    std::set<std::string> missing_products;
    if (!arguments.manifest.empty() &&
        !load_manifest_products(arguments.manifest, manifest_products, missing_products, error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }

    std::map<std::string, std::filesystem::path> files;
    std::filesystem::recursive_directory_iterator iterator(
        arguments.input, std::filesystem::directory_options::skip_permission_denied, code);
    if (code) {
        std::fprintf(stderr, "whale_pak: failed to scan %s: %s\n", arguments.input.string().c_str(),
                     code.message().c_str());
        return 1;
    }
    const std::filesystem::path output_absolute =
        std::filesystem::absolute(arguments.output, code).lexically_normal();
    code.clear();
    // With a manifest, the manifest is the complete product list. Keep the
    // manifest file itself (packed with a path-derived id) but reject anything
    // else: a stale product must not be packed under a synthetic identity.
    const bool products_only = !arguments.manifest.empty();
    std::filesystem::path manifest_absolute;
    if (products_only) {
        manifest_absolute =
            std::filesystem::absolute(arguments.manifest, code).lexically_normal();
        if (code) {
            std::fprintf(stderr, "whale_pak: failed to resolve %s: %s\n",
                         arguments.manifest.string().c_str(), code.message().c_str());
            return 1;
        }
    }
    for (const std::filesystem::directory_entry& entry : iterator) {
        if (!entry.is_regular_file(code)) {
            continue;
        }
        const std::filesystem::path absolute =
            std::filesystem::absolute(entry.path(), code).lexically_normal();
        if (code) {
            std::fprintf(stderr, "whale_pak: failed to resolve %s: %s\n", entry.path().string().c_str(),
                         code.message().c_str());
            return 1;
        }
        if (absolute == output_absolute) {
            continue;
        }
        const std::filesystem::path relative = std::filesystem::relative(entry.path(), arguments.input, code);
        if (code) {
            std::fprintf(stderr, "whale_pak: failed to relativize %s: %s\n", entry.path().string().c_str(),
                         code.message().c_str());
            return 1;
        }
        const std::string filename = entry.path().filename().string();
        if (filename == ".whalecook-state" || entry.path().extension() == ".tmp" ||
            filename.find(".whaletmp") != std::string::npos) {
            continue;
        }
        const std::string normalized = asset::normalize_pak_path(relative.generic_string());
        if (normalized.empty()) {
            std::fprintf(stderr, "whale_pak: invalid packed path for %s\n", entry.path().string().c_str());
            return 1;
        }
        if (products_only && !manifest_products.contains(normalized) &&
            absolute != manifest_absolute) {
            std::fprintf(stderr,
                         "whale_pak: %s is not listed in the cooked manifest\n",
                         normalized.c_str());
            return 1;
        }
        if (!files.emplace(normalized, entry.path()).second) {
            std::fprintf(stderr, "whale_pak: duplicate packed path %s\n", normalized.c_str());
            return 1;
        }
    }

    std::vector<asset::PakBuildEntry> entries;
    entries.reserve(files.size());
    for (const auto& [path, file_path] : files) {
        asset::PakBuildEntry entry;
        entry.path = path;
        entry.compress = arguments.compress;
        if (!read_file(file_path, entry.bytes, error)) {
            std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
            return 1;
        }
        const auto product = manifest_products.find(path);
        if (product != manifest_products.end()) {
            entry.id = std::get<0>(product->second);
            entry.kind = std::get<1>(product->second);
            entry.sub = std::get<2>(product->second);
            missing_products.erase(path);
        } else {
            entry.id = asset::make_asset_id(path);
        }
        entries.push_back(std::move(entry));
    }

    if (!missing_products.empty()) {
        std::fprintf(stderr, "whale_pak: manifest product is missing from the input: %s\n",
                     missing_products.begin()->c_str());
        return 1;
    }

    const asset::PakBuildResult built = asset::build_pak(entries, arguments.options, &error);
    if (built.bytes.size() < asset::kPakHeaderSize) {
        std::fprintf(stderr, "whale_pak: %s\n", error.empty() ? "failed to build pak" : error.c_str());
        return 1;
    }
    if (arguments.repro) {
        const asset::PakBuildResult second = asset::build_pak(entries, arguments.options, &error);
        if (second.bytes != built.bytes) {
            std::fprintf(stderr, "whale_pak: repro mismatch (%016llx vs %016llx)\n",
                         static_cast<unsigned long long>(built.digest.hi),
                         static_cast<unsigned long long>(second.digest.hi));
            return 1;
        }
        std::printf("repro: deterministic\n");
    }
    if (!write_file_atomic(arguments.output, built.bytes, error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }

    std::printf("packed %zu entries, %zu bytes\n", entries.size(), built.bytes.size());
    std::printf("build id: %016llx\n", static_cast<unsigned long long>(built.build_id));
    std::printf("digest:   %s\n", built.digest.hex().c_str());
    return 0;
}

bool parse_patch(int argc, char** argv, PatchArguments& arguments, std::string& error) {
    for (int index = 2; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                set_error(error, std::string("missing value for ") + name);
                return {};
            }
            return argv[++index];
        };
        if (argument == "--base" || argument == "-b") {
            arguments.base = value("--base");
        } else if (argument == "--layer" || argument == "-l") {
            arguments.layers.emplace_back(value("--layer"));
        } else if (argument == "--parent-manifest") {
            arguments.parents.emplace_back(value("--parent-manifest"));
        } else if (argument == "--input" || argument == "-i") {
            arguments.input = value("--input");
        } else if (argument == "--output" || argument == "-o") {
            arguments.output = value("--output");
        } else if (argument == "--manifest-out") {
            arguments.manifest_out = value("--manifest-out");
        } else if (argument == "--removed") {
            arguments.removals.push_back(value("--removed"));
        } else if (argument == "--package") {
            arguments.package = value("--package");
        } else if (argument == "--platform") {
            arguments.platform = value("--platform");
        } else if (argument == "--no-delta") {
            arguments.options.allow_delta = false;
        } else if (argument == "--compress") {
            arguments.options.compress = true;
        } else if (argument == "--repro") {
            arguments.repro = true;
        } else if (argument == "--zstd-level") {
            const std::string text = value("--zstd-level");
            u32 level = 0;
            if (!parse_u32(text, level) || level < 1 || level > 19) {
                set_error(error, "invalid --zstd-level value");
                return false;
            }
            arguments.options.zstd_level = static_cast<i32>(level);
        } else if (argument == "--align") {
            const std::string text = value("--align");
            if (!parse_u32(text, arguments.options.alignment) ||
                !valid_alignment(arguments.options.alignment)) {
                set_error(error, "invalid --align value");
                return false;
            }
        } else if (argument == "--help" || argument == "-h") {
            arguments.help = true;
        } else {
            set_error(error, "unknown argument " + std::string(argument));
            return false;
        }
        if (!error.empty()) {
            return false;
        }
    }
    if (arguments.help) {
        return true;
    }
    if (arguments.base.empty()) {
        set_error(error, "--base is required");
        return false;
    }
    if (arguments.input.empty()) {
        set_error(error, "--input is required");
        return false;
    }
    if (arguments.output.empty()) {
        set_error(error, "--output is required");
        return false;
    }
    if (arguments.manifest_out.empty()) {
        set_error(error, "--manifest-out is required");
        return false;
    }
    if (arguments.layers.size() != arguments.parents.size()) {
        set_error(error, "each --layer needs a matching --parent-manifest");
        return false;
    }
    return true;
}

int run_patch(const PatchArguments& arguments) {
    asset::PatchBuildConfig config;
    config.base_layers.push_back(arguments.base);
    for (const std::filesystem::path& layer : arguments.layers) {
        config.base_layers.push_back(layer);
    }
    config.parent_patch_manifests = arguments.parents;
    config.new_content = arguments.input;
    config.removals = arguments.removals;
    config.package = arguments.package;
    config.platform = arguments.platform;
    config.options = arguments.options;

    const asset::PatchBuildResult built = asset::build_patch(config);
    if (!built.ok) {
        std::fprintf(stderr, "whale_pak: %s\n", built.error.c_str());
        return 1;
    }
    if (arguments.repro) {
        const asset::PatchBuildResult second = asset::build_patch(config);
        if (!second.ok || second.pak_bytes != built.pak_bytes ||
            second.manifest_bytes != built.manifest_bytes) {
            std::fprintf(stderr, "whale_pak: repro mismatch\n");
            return 1;
        }
        std::printf("repro: deterministic\n");
    }
    std::string error;
    if (!asset::write_patch(arguments.output, arguments.manifest_out, built, &error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }
    std::printf("patch %llu: %u added, %u updated, %u unchanged, %u delta, %u removed\n",
                static_cast<unsigned long long>(built.manifest.sequence), built.added_products,
                built.updated_products, built.unchanged_products, built.delta_products,
                built.removed_products);
    std::printf("pak build id: %016llx\n", static_cast<unsigned long long>(built.manifest.pak_build_id));
    std::printf("pak bytes: %zu, changed raw bytes: %llu\n", built.pak_bytes.size(),
                static_cast<unsigned long long>(built.changed_raw_bytes));
    return 0;
}

int run_list(const std::filesystem::path& path) {
    asset::PakReader reader;
    std::string error;
    if (!reader.open(path, &error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }
    std::printf("version %u.%u, entries %zu, build %016llx\n", reader.major(), reader.minor(), reader.size(),
                static_cast<unsigned long long>(reader.build_id()));
    for (const asset::PakEntry& entry : reader.entries()) {
        std::printf("%s\t%s\t%u/%u\t%llu\t%llu\t%s\t%s\n", entry.path.c_str(),
                    asset::asset_id_to_string(entry.id).c_str(), static_cast<unsigned>(entry.kind), entry.sub,
                    static_cast<unsigned long long>(entry.raw_size),
                    static_cast<unsigned long long>(entry.stored_size), codec_name(entry.codec),
                    entry.hash.hex().c_str());
    }
    return 0;
}

bool parse_verify(int argc, char** argv, VerifyArguments& arguments, std::string& error) {
    if (argc < 3) {
        set_error(error, "verify requires a pak path");
        return false;
    }
    arguments.pak = argv[2];
    for (int index = 3; index < argc; ++index) {
        const std::string_view argument = argv[index];
        if (argument == "--layer" || argument == "-l") {
            if (index + 1 >= argc) {
                set_error(error, "missing value for --layer");
                return false;
            }
            arguments.layers.emplace_back(argv[++index]);
        } else if (argument == "--help" || argument == "-h") {
            arguments.help = true;
        } else {
            set_error(error, "unknown argument " + std::string(argument));
            return false;
        }
    }
    return true;
}

int run_verify(const VerifyArguments& arguments) {
    asset::LayeredPak layered;
    std::string error;
    for (const std::filesystem::path& layer : arguments.layers) {
        if (!layered.add_layer(layer, {}, &error)) {
            std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
            return 1;
        }
    }
    if (!layered.add_layer(arguments.pak, {}, &error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }
    if (!layered.verify(&error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }
    const asset::PakReader& top = layered.layer(layered.layer_count() - 1);
    std::printf("verified %zu layers, %zu entries, build %016llx\n", layered.layer_count(),
                top.size(), static_cast<unsigned long long>(top.build_id()));
    return 0;
}

bool parse_extract(int argc, char** argv, ExtractArguments& arguments, std::string& error) {
    if (argc < 3) {
        set_error(error, "extract requires a pak path");
        return false;
    }
    arguments.pak = argv[2];
    for (int index = 3; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                set_error(error, std::string("missing value for ") + name);
                return {};
            }
            return argv[++index];
        };
        if (argument == "--output" || argument == "-o") {
            arguments.output = value("--output");
        } else if (argument == "--path" || argument == "-p") {
            arguments.path = value("--path");
        } else if (argument == "--help" || argument == "-h") {
            arguments.help = true;
        } else {
            set_error(error, "unknown argument " + std::string(argument));
            return false;
        }
        if (!error.empty()) {
            return false;
        }
    }
    if (arguments.help) {
        return true;
    }
    if (arguments.output.empty()) {
        set_error(error, "--output is required");
        return false;
    }
    return true;
}

int run_extract(const ExtractArguments& arguments) {
    asset::PakReader reader;
    std::string error;
    if (!reader.open(arguments.pak, &error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }

    asset::PakExtractOptions options;
    options.path = arguments.path;
    asset::PakExtractResult result;
    if (!asset::extract_pak(reader, arguments.output, result, options, &error)) {
        std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
        return 1;
    }
    std::printf("extracted %zu entries (%llu bytes) to %s\n", result.entries,
                static_cast<unsigned long long>(result.bytes), arguments.output.string().c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }
    const std::string_view command = argv[1];
    std::string error;

    if (command == "--help" || command == "-h" || command == "help") {
        print_usage();
        return 0;
    }

    if (command == "pack") {
        PackArguments arguments;
        if (!parse_pack(argc, argv, arguments, error)) {
            std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
            print_usage();
            return 2;
        }
        if (arguments.help) {
            print_usage();
            return 0;
        }
        return run_pack(arguments);
    }

    if (command == "patch") {
        PatchArguments arguments;
        if (!parse_patch(argc, argv, arguments, error)) {
            std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
            print_usage();
            return 2;
        }
        if (arguments.help) {
            print_usage();
            return 0;
        }
        return run_patch(arguments);
    }

    if (command == "list") {
        if (argc != 3) {
            std::fprintf(stderr, "whale_pak: list requires exactly one pak path\n");
            return 2;
        }
        return run_list(argv[2]);
    }

    if (command == "verify") {
        VerifyArguments arguments;
        if (!parse_verify(argc, argv, arguments, error)) {
            std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
            print_usage();
            return 2;
        }
        if (arguments.help) {
            print_usage();
            return 0;
        }
        return run_verify(arguments);
    }

    if (command == "extract") {
        ExtractArguments arguments;
        if (!parse_extract(argc, argv, arguments, error)) {
            std::fprintf(stderr, "whale_pak: %s\n", error.c_str());
            print_usage();
            return 2;
        }
        if (arguments.help) {
            print_usage();
            return 0;
        }
        return run_extract(arguments);
    }

    std::fprintf(stderr, "whale_pak: unknown command %s\n", std::string(command).c_str());
    print_usage();
    return 2;
}
