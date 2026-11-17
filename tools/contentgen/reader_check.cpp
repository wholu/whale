// Reads a cooked contentgen bundle through the normal whale_asset loaders and
// the Mosaic world-manifest reader. This is the proof that generated content
// survives the same path as authored content; it never re-implements the
// .kmesh/.ktex/manifest containers.

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Hash.h"
#include "whale/asset/Manifest.h"
#include "whale/mosaic/WorldAsset.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Options {
    std::filesystem::path cooked;
    std::filesystem::path world;
    unsigned expect_assets = 0;
    unsigned expect_actors = 0;
    bool expect_assets_set = false;
    bool expect_actors_set = false;
    bool json = false;
};

void print_usage() {
    std::printf("whale_contentgen_check - read a cooked contentgen bundle\n"
                "\n"
                "Usage:\n"
                "  whale_contentgen_check --cooked <dir> [--world <scene.whaleworld>]\n"
                "      [--expect-assets N] [--expect-actors N] [--json]\n");
}

bool parse_u32(std::string_view text, unsigned& value) {
    if (text.empty()) {
        return false;
    }
    unsigned long long parsed = 0;
    for (const char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        parsed = parsed * 10ULL + static_cast<unsigned long long>(character - '0');
        if (parsed > 0xFFFFFFFFULL) {
            return false;
        }
    }
    value = static_cast<unsigned>(parsed);
    return true;
}

bool parse_arguments(int argc, char** argv, Options& options, std::string& error) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument = argv[index];
        const auto value = [&](const char* name) -> std::string {
            if (index + 1 >= argc) {
                error = std::string("missing value for ") + name;
                return {};
            }
            return argv[++index];
        };
        if (argument == "--cooked") {
            options.cooked = value("--cooked");
        } else if (argument == "--world") {
            options.world = value("--world");
        } else if (argument == "--expect-assets") {
            const std::string text = value("--expect-assets");
            if (!parse_u32(text, options.expect_assets)) {
                error = "invalid --expect-assets value";
                return false;
            }
            options.expect_assets_set = true;
        } else if (argument == "--expect-actors") {
            const std::string text = value("--expect-actors");
            if (!parse_u32(text, options.expect_actors)) {
                error = "invalid --expect-actors value";
                return false;
            }
            options.expect_actors_set = true;
        } else if (argument == "--json") {
            options.json = true;
        } else if (argument == "--help" || argument == "-h") {
            print_usage();
            std::exit(0);
        } else {
            error = "unknown argument " + std::string(argument);
            return false;
        }
    }
    if (options.cooked.empty()) {
        error = "--cooked is required";
        return false;
    }
    return true;
}

std::string json_escape(std::string_view text) {
    std::string result;
    result.reserve(text.size() + 8);
    for (const char character : text) {
        switch (character) {
        case '"':
            result += "\\\"";
            break;
        case '\\':
            result += "\\\\";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                char buffer[8] = {};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                              static_cast<unsigned>(static_cast<unsigned char>(character)));
                result += buffer;
            } else {
                result.push_back(character);
            }
            break;
        }
    }
    return result;
}

bool safe_relative_path(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.back() == '/') {
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t separator = path.find('/', start);
        const std::size_t end = separator == std::string_view::npos ? path.size() : separator;
        const std::string_view component = path.substr(start, end - start);
        if (component.empty() || component == "." || component == "..") {
            return false;
        }
        if (separator == std::string_view::npos) {
            break;
        }
        start = separator + 1;
    }
    return path.find('\\') == std::string_view::npos && path.find(':') == std::string_view::npos;
}

bool read_file(const std::filesystem::path& path, std::vector<whale::u8>& bytes, std::string& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "cannot open " + path.string();
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        error = "cannot size " + path.string();
        return false;
    }
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<whale::usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            error = "cannot read " + path.string();
            return false;
        }
    }
    return true;
}

bool finite_bounds(const whale::asset::CookedMesh& mesh) {
    const auto finite = [](const whale::Vec3& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    if (!finite(mesh.bounds_min) || !finite(mesh.bounds_max)) {
        return false;
    }
    return mesh.bounds_min.x <= mesh.bounds_max.x && mesh.bounds_min.y <= mesh.bounds_max.y &&
           mesh.bounds_min.z <= mesh.bounds_max.z &&
           (mesh.bounds_max.x - mesh.bounds_min.x) > 0.0f &&
           (mesh.bounds_max.y - mesh.bounds_min.y) > 0.0f &&
           (mesh.bounds_max.z - mesh.bounds_min.z) > 0.0f;
}

struct Summary {
    unsigned assets = 0;
    unsigned meshes = 0;
    unsigned textures = 0;
    unsigned products = 0;
    unsigned actors = 0;
    whale::u64 bytes = 0;
};

bool fail(bool json, const std::string& code, const std::string& message, int exit_code = 1) {
    if (json) {
        std::printf("{\"ok\":false,\"code\":\"%s\",\"error\":\"%s\"}\n", json_escape(code).c_str(),
                    json_escape(message).c_str());
    } else {
        std::fprintf(stderr, "whale_contentgen_check: %s: %s\n", code.c_str(), message.c_str());
    }
    return exit_code == 0;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    std::string error;
    if (!parse_arguments(argc, argv, options, error)) {
        std::fprintf(stderr, "whale_contentgen_check: %s\n", error.c_str());
        print_usage();
        return 2;
    }

    whale::asset::CookedManifest manifest;
    std::string load_error;
    const std::filesystem::path manifest_path = options.cooked / "manifest.whalebin";
    if (!whale::asset::load_manifest(manifest_path, manifest, &load_error)) {
        fail(options.json, "manifest.read", load_error);
        return 1;
    }
    if (options.expect_assets_set && manifest.assets.size() != options.expect_assets) {
        fail(options.json, "manifest.count",
             "manifest has " + std::to_string(manifest.assets.size()) + " assets, expected " +
                 std::to_string(options.expect_assets));
        return 1;
    }

    Summary summary;
    summary.assets = static_cast<unsigned>(manifest.assets.size());
    std::set<std::string> product_paths;
    for (const whale::asset::ManifestAsset& asset_info : manifest.assets) {
        if (asset_info.products.empty()) {
            fail(options.json, "asset.products", "asset '" + asset_info.name + "' has no products");
            return 1;
        }
        for (const whale::asset::ProductInfo& product : asset_info.products) {
            if (!safe_relative_path(product.path)) {
                fail(options.json, "product.path",
                     "asset '" + asset_info.name + "' has an unsafe product path '" + product.path + "'");
                return 1;
            }
            const std::filesystem::path path = options.cooked / product.path;
            std::vector<whale::u8> bytes;
            if (!read_file(path, bytes, load_error)) {
                fail(options.json, "product.read", load_error);
                return 1;
            }
            if (bytes.size() != product.size) {
                fail(options.json, "product.size",
                     "product '" + product.path + "' is " + std::to_string(bytes.size()) +
                         " bytes, manifest records " + std::to_string(product.size));
                return 1;
            }
            const whale::asset::Hash128 actual = whale::asset::hash128(bytes);
            if (!(actual == product.hash)) {
                fail(options.json, "product.hash",
                     "product '" + product.path + "' hash does not match the manifest");
                return 1;
            }
            summary.bytes += bytes.size();
            summary.products += 1;
            if (product.kind != whale::asset::ProductKind::Mesh &&
                product.kind != whale::asset::ProductKind::Texture) {
                continue;
            }
            product_paths.insert(product.path);
            if (product.kind == whale::asset::ProductKind::Mesh) {
                whale::asset::CookedMesh mesh;
                if (!whale::asset::parse_cooked_mesh(bytes, mesh, &load_error)) {
                    fail(options.json, "mesh.parse",
                         "asset '" + asset_info.name + "': " + load_error);
                    return 1;
                }
                if (!mesh.valid() || mesh.vertices.empty() || mesh.indices.empty() ||
                    mesh.submeshes.empty()) {
                    fail(options.json, "mesh.empty",
                         "asset '" + asset_info.name + "' has an empty cooked mesh");
                    return 1;
                }
                if (!finite_bounds(mesh)) {
                    fail(options.json, "mesh.bounds",
                         "asset '" + asset_info.name + "' has non-finite or zero-extent bounds");
                    return 1;
                }
                if (mesh.indices.size() % 3 != 0) {
                    fail(options.json, "mesh.indices",
                         "asset '" + asset_info.name + "' index count is not a multiple of three");
                    return 1;
                }
                for (const whale::u32 index : mesh.indices) {
                    if (index >= mesh.vertices.size()) {
                        fail(options.json, "mesh.indices",
                             "asset '" + asset_info.name + "' has an out-of-range index");
                        return 1;
                    }
                }
                summary.meshes += 1;
            } else {
                whale::asset::CookedTexture texture;
                if (!whale::asset::parse_cooked_texture(bytes, texture, &load_error)) {
                    fail(options.json, "texture.parse",
                         "asset '" + asset_info.name + "': " + load_error);
                    return 1;
                }
                if (texture.width == 0 || texture.height == 0 || texture.mips.empty()) {
                    fail(options.json, "texture.empty",
                         "asset '" + asset_info.name + "' has an empty cooked texture");
                    return 1;
                }
                summary.textures += 1;
            }
        }
    }

    if (!options.world.empty()) {
        whale::WorldAsset world;
        if (!world.load(options.world, &load_error)) {
            fail(options.json, "world.read", load_error);
            return 1;
        }
        summary.actors = static_cast<unsigned>(world.actor_count());
        if (options.expect_actors_set && summary.actors != options.expect_actors) {
            fail(options.json, "world.count",
                 "world has " + std::to_string(summary.actors) + " actors, expected " +
                     std::to_string(options.expect_actors));
            return 1;
        }
        for (const whale::ActorRecord& actor : world.actors()) {
            if (actor.mesh.empty()) {
                fail(options.json, "world.mesh",
                     "actor '" + actor.name + "' has no cooked mesh reference");
                return 1;
            }
            if (product_paths.find(actor.mesh) == product_paths.end()) {
                fail(options.json, "world.mesh",
                     "actor '" + actor.name + "' references uncooked product '" + actor.mesh + "'");
                return 1;
            }
        }
    }

    if (options.json) {
        std::printf(
            "{\"ok\":true,\"assets\":%u,\"meshes\":%u,\"textures\":%u,\"products\":%u,"
            "\"actors\":%u,\"checkedBytes\":%llu}\n",
            summary.assets, summary.meshes, summary.textures, summary.products, summary.actors,
            static_cast<unsigned long long>(summary.bytes));
    } else {
        std::printf("read %u assets (%u meshes, %u textures, %u products, %u actors, %llu bytes)\n",
                    summary.assets, summary.meshes, summary.textures, summary.products,
                    summary.actors, static_cast<unsigned long long>(summary.bytes));
    }
    return 0;
}
