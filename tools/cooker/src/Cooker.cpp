#include "whale/cooker/Cooker.h"

#include "whale/core/AtomicFile.h"

#include "whale/asset/Strata.h"
#include "whale/asset/StrataFormat.h"
#include "whale/asset/VirtualTexture.h"

#include "Json.h"
#include "whale/asset/Gltf.h"
#include "whale/math/Mat4.h"

#include <algorithm>
#include <cctype>
#include <cgltf.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <meshoptimizer.h>
#include <set>
#include <span>
#include <string_view>
#include <utility>

namespace whale::cooker {
namespace {

using asset::AssetId;
using asset::CookedMesh;
using asset::CookedMeshlet;
using asset::CookedSubmesh;
using asset::Hash128;
using asset::Hasher;
using asset::ManifestAsset;
using asset::ProductInfo;
using asset::ProductKind;

constexpr const char* kStateMagic = "WHALECACHE";
constexpr u32 kStateVersion = 1;
constexpr u32 kMeshletMaxVertices = 64;
constexpr u32 kMeshletMaxTriangles = 128;
constexpr u64 kMaxStateBytes = 64ull * 1024ull * 1024ull;
constexpr u64 kMaxCachedProductBytes = 2ull * 1024ull * 1024ull * 1024ull;

void set_error(std::string* error, std::string message);

[[nodiscard]] std::string fold_ascii(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

// Cache paths are attacker-controlled data, not just a memo. Accept only the
// same canonical relative form the manifest enforces.
[[nodiscard]] bool valid_product_path(std::string_view path) {
    if (path.empty() || path.size() > 4096 || path.front() == '/' || path.back() == '/') {
        return false;
    }
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) != 0 &&
        path[1] == ':') {
        return false;
    }
    usize component_start = 0;
    for (usize index = 0; index <= path.size(); ++index) {
        if (index != path.size() && path[index] != '/') {
            const unsigned char value = static_cast<unsigned char>(path[index]);
            if (value < 0x20 || value == '\\') {
                return false;
            }
            continue;
        }
        const std::string_view component = path.substr(component_start, index - component_start);
        if (component.empty() || component == "." || component == "..") {
            return false;
        }
        component_start = index + 1;
    }
    return true;
}

[[nodiscard]] bool resolve_output_path(const std::filesystem::path& output, const std::string& relative,
                                       std::filesystem::path& resolved, std::string* error) {
    if (!valid_product_path(relative)) {
        set_error(error, "cached product path is not a canonical relative path");
        return false;
    }
    std::error_code code;
    const std::filesystem::path canonical_root = std::filesystem::weakly_canonical(output, code);
    if (code) {
        set_error(error, "failed to resolve the output root: " + code.message());
        return false;
    }
    const std::filesystem::path candidate = canonical_root / std::filesystem::path(relative);
    const std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, code);
    if (code) {
        set_error(error, "failed to resolve a cached product: " + code.message());
        return false;
    }
    const std::filesystem::path inside = std::filesystem::relative(canonical, canonical_root, code);
    if (code || inside.empty() || inside.is_absolute()) {
        set_error(error, "cached product path escapes the output root");
        return false;
    }
    for (const std::filesystem::path& part : inside) {
        if (part == "..") {
            set_error(error, "cached product path escapes the output root");
            return false;
        }
    }
    resolved = canonical;
    return true;
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes, std::string* error) {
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

bool write_file_atomic(const std::filesystem::path& path, std::span<const u8> bytes, std::string* error) {
    return whale::core::write_file_atomic(path, bytes, error);
}

[[nodiscard]] std::string generic_relative(const std::filesystem::path& path,
                                           const std::filesystem::path& root, std::string* error) {
    std::error_code code;
    const std::filesystem::path canonical_root = std::filesystem::weakly_canonical(root, code);
    if (code) {
        set_error(error, "failed to resolve source root: " + code.message());
        return {};
    }
    const std::filesystem::path canonical_path = std::filesystem::weakly_canonical(path, code);
    if (code) {
        set_error(error, "failed to resolve " + path.string() + ": " + code.message());
        return {};
    }
    const std::filesystem::path relative = canonical_path.lexically_relative(canonical_root);
    const auto first = relative.begin();
    if (relative.empty() || (first != relative.end() && *first == "..")) {
        set_error(error, path.string() + " is outside the source root");
        return {};
    }
    return relative.generic_string();
}

[[nodiscard]] std::string percent_decode(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (usize index = 0; index < text.size(); ++index) {
        if (text[index] == '%' && index + 2 < text.size() &&
            std::isxdigit(static_cast<unsigned char>(text[index + 1])) != 0 &&
            std::isxdigit(static_cast<unsigned char>(text[index + 2])) != 0) {
            const auto digit = [](char value) -> int {
                if (value >= '0' && value <= '9') {
                    return value - '0';
                }
                if (value >= 'a' && value <= 'f') {
                    return value - 'a' + 10;
                }
                return value - 'A' + 10;
            };
            result.push_back(static_cast<char>(digit(text[index + 1]) * 16 + digit(text[index + 2])));
            index += 2;
        } else {
            result.push_back(text[index]);
        }
    }
    return result;
}

[[nodiscard]] bool is_data_uri(const char* uri) {
    return uri != nullptr && std::strncmp(uri, "data:", 5) == 0;
}

bool discover_file_dependency(const std::filesystem::path& source, const std::filesystem::path& source_root,
                              std::vector<SourceFile>& files, std::string* error) {
    files.clear();
    SourceFile file;
    file.path = generic_relative(source, source_root, error);
    if (file.path.empty()) {
        return false;
    }
    std::vector<u8> bytes;
    if (!read_file(source, bytes, error)) {
        return false;
    }
    file.size = bytes.size();
    file.hash = asset::hash128(bytes);
    files.push_back(std::move(file));
    return true;
}

bool discover_gltf_dependencies(const std::filesystem::path& source, const std::filesystem::path& source_root,
                                std::vector<SourceFile>& files, std::string* error) {
    files.clear();

    SourceFile source_file;
    source_file.path = generic_relative(source, source_root, error);
    if (source_file.path.empty()) {
        return false;
    }
    std::vector<u8> source_bytes;
    if (!read_file(source, source_bytes, error)) {
        return false;
    }
    source_file.size = source_bytes.size();
    source_file.hash = asset::hash128(source_bytes);
    files.push_back(source_file);

    cgltf_options options{};
    cgltf_data* data = nullptr;
    const cgltf_result result = cgltf_parse_file(&options, source.string().c_str(), &data);
    if (result != cgltf_result_success || data == nullptr) {
        set_error(error, "failed to parse glTF " + source.string());
        return false;
    }

    std::map<std::string, std::filesystem::path> external;
    bool outside_root = false;
    const auto add_uri = [&](const char* uri) {
        if (uri == nullptr || uri[0] == '\0' || is_data_uri(uri)) {
            return;
        }
        const std::string decoded = percent_decode(uri);
        const std::filesystem::path resolved = source.parent_path() / decoded;
        const std::string relative = generic_relative(resolved, source_root, nullptr);
        if (relative.empty()) {
            outside_root = true;
            return;
        }
        external.emplace(relative, resolved);
    };

    for (cgltf_size index = 0; index < data->buffers_count; ++index) {
        add_uri(data->buffers[index].uri);
    }
    for (cgltf_size index = 0; index < data->images_count; ++index) {
        add_uri(data->images[index].uri);
    }
    cgltf_free(data);

    if (outside_root) {
        set_error(error, "glTF dependency escapes the source root");
        return false;
    }

    for (const auto& [relative, resolved] : external) {
        SourceFile file;
        file.path = relative;
        std::vector<u8> bytes;
        if (!read_file(resolved, bytes, error)) {
            set_error(error, "missing glTF dependency " + relative);
            return false;
        }
        file.size = bytes.size();
        file.hash = asset::hash128(bytes);
        files.push_back(file);
    }
    return true;
}

[[nodiscard]] Hash128 combined_source_hash(const std::vector<SourceFile>& files) {
    Hasher hasher;
    hasher.update(std::string_view("whale-cook-source-v1"));
    hasher.update_u64(files.size());
    for (const SourceFile& file : files) {
        hasher.update_u64(file.path.size());
        hasher.update(file.path);
        hasher.update_u64(file.size);
        hasher.update_hash(file.hash);
    }
    return hasher.finish();
}

[[nodiscard]] bool vertex_is_finite(const asset::MeshVertex& vertex) {
    return std::isfinite(vertex.position.x) && std::isfinite(vertex.position.y) &&
           std::isfinite(vertex.position.z) && std::isfinite(vertex.normal.x) &&
           std::isfinite(vertex.normal.y) && std::isfinite(vertex.normal.z) && std::isfinite(vertex.uv.x) &&
           std::isfinite(vertex.uv.y) && std::isfinite(vertex.tangent.x) && std::isfinite(vertex.tangent.y) &&
           std::isfinite(vertex.tangent.z) && std::isfinite(vertex.tangent.w) &&
           std::isfinite(vertex.joints.x) && std::isfinite(vertex.joints.y) &&
           std::isfinite(vertex.joints.z) && std::isfinite(vertex.joints.w) &&
           std::isfinite(vertex.weights.x) && std::isfinite(vertex.weights.y) &&
           std::isfinite(vertex.weights.z) && std::isfinite(vertex.weights.w);
}

bool cook_mesh_from_model(asset::Model& model, const MeshCookOptions& options, CookedMesh& mesh,
                          std::string* error) {
    if (!model.valid()) {
        set_error(error, "glTF contains no geometry");
        return false;
    }

    // Bake the mesh-node transform so the cooked product is standalone. The
    // loader already bakes skinned vertices and leaves identity there.
    const Mat4 transform = model.transform;
    const Mat4 normal_transform = transform.inverse().transposed();
    for (asset::MeshVertex& vertex : model.vertices) {
        vertex.position = transform.transform_point(vertex.position);
        vertex.normal = normalize(normal_transform.transform_direction(vertex.normal));
        vertex.tangent =
            Vec4(normalize(normal_transform.transform_direction(vertex.tangent.xyz())), vertex.tangent.w);
    }

    if (options.max_vertices != 0 && model.vertices.size() > options.max_vertices) {
        set_error(error, "mesh has " + std::to_string(model.vertices.size()) +
                             " vertices, above max_vertices " + std::to_string(options.max_vertices));
        return false;
    }

    for (const asset::MeshVertex& vertex : model.vertices) {
        if (!vertex_is_finite(vertex)) {
            set_error(error, "mesh contains a non-finite vertex");
            return false;
        }
    }
    for (const u32 index : model.indices) {
        if (index >= model.vertices.size()) {
            set_error(error, "mesh contains an out-of-range index");
            return false;
        }
    }
    for (const asset::Submesh& submesh : model.submeshes) {
        if (submesh.first_index > model.indices.size() ||
            submesh.index_count > model.indices.size() - submesh.first_index ||
            submesh.index_count % 3 != 0) {
            set_error(error, "mesh contains an invalid submesh range");
            return false;
        }
    }

    mesh = CookedMesh{};
    // In-memory hint for the Strata builder: only a skinned source gets a page
    // joint/weight section, and the .kmesh bytes are unchanged either way.
    mesh.skinned = model.skinned;
    mesh.vertices = std::move(model.vertices);
    mesh.indices = std::move(model.indices);
    mesh.submeshes.reserve(model.submeshes.size());
    for (const asset::Submesh& submesh : model.submeshes) {
        mesh.submeshes.push_back(
            CookedSubmesh{submesh.first_index, submesh.index_count, submesh.material_index, 0});
    }

    mesh.bounds_min = mesh.vertices.front().position;
    mesh.bounds_max = mesh.vertices.front().position;
    for (const asset::MeshVertex& vertex : mesh.vertices) {
        mesh.bounds_min = {std::min(mesh.bounds_min.x, vertex.position.x),
                           std::min(mesh.bounds_min.y, vertex.position.y),
                           std::min(mesh.bounds_min.z, vertex.position.z)};
        mesh.bounds_max = {std::max(mesh.bounds_max.x, vertex.position.x),
                           std::max(mesh.bounds_max.y, vertex.position.y),
                           std::max(mesh.bounds_max.z, vertex.position.z)};
    }

    // Meshlets describe LOD0 only. Capture the base counts before the chain
    // appends decimated geometry to the same arrays.
    const usize base_index_count = mesh.indices.size();
    const usize base_vertex_count = mesh.vertices.size();

    const auto finish_mesh = [&]() -> bool { return build_lod_chain(mesh, options.lods, error); };

    if (!options.meshlets || base_index_count < 3) {
        return finish_mesh();
    }

    const size_t bound = meshopt_buildMeshletsBound(base_index_count, kMeshletMaxVertices, kMeshletMaxTriangles);
    if (bound == 0) {
        return finish_mesh();
    }

    std::vector<meshopt_Meshlet> raw(bound);
    // meshopt_buildMeshlets requires the worst-case capacity from its own
    // bound, not index_count: a meshlet may emit up to max_vertices entries and
    // max_triangles*3 micro-indices. Index count is not a safe upper bound and
    // under-allocating here corrupts the debug heap on dense meshes.
    std::vector<u32> meshlet_vertices(bound * kMeshletMaxVertices);
    std::vector<u8> meshlet_triangles(bound * kMeshletMaxTriangles * 3);
    const size_t count = meshopt_buildMeshlets(
        raw.data(), meshlet_vertices.data(), meshlet_triangles.data(), mesh.indices.data(), base_index_count,
        &mesh.vertices.front().position.x, base_vertex_count, sizeof(asset::MeshVertex), kMeshletMaxVertices,
        kMeshletMaxTriangles, 0.0f);
    if (count == 0) {
        return finish_mesh();
    }

    raw.resize(count);
    // Trim to the real high-water mark, not blindly to the last record: the
    // builder is free to emit records in any order and an earlier record may
    // own the largest slice. Trimming below any record poisons the vector tail
    // under ASan and reads uninitialised bytes in a release build.
    u32 meshlet_vertex_total = 0;
    u32 meshlet_triangle_total = 0;
    for (const meshopt_Meshlet& meshlet : raw) {
        meshlet_vertex_total = std::max(meshlet_vertex_total, meshlet.vertex_offset + meshlet.vertex_count);
        // meshopt_Meshlet::triangle_count counts triangles; the micro-index
        // stream stores three bytes per triangle.
        meshlet_triangle_total = std::max(
            meshlet_triangle_total, meshlet.triangle_offset + meshlet.triangle_count * 3);
    }
    meshlet_vertices.resize(meshlet_vertex_total);
    meshlet_triangles.resize(meshlet_triangle_total);

    mesh.meshlets.reserve(raw.size());
    for (const meshopt_Meshlet& source : raw) {
        const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
            meshlet_vertices.data() + source.vertex_offset, meshlet_triangles.data() + source.triangle_offset,
            source.triangle_count, &mesh.vertices.front().position.x, base_vertex_count,
            sizeof(asset::MeshVertex));

        CookedMeshlet meshlet;
        meshlet.vertex_offset = source.vertex_offset;
        meshlet.triangle_offset = source.triangle_offset;
        meshlet.vertex_count = source.vertex_count;
        // The cooked product stores the micro-index count, not the triangle
        // count, so triangle_count is always a multiple of three.
        meshlet.triangle_count = source.triangle_count * 3;
        meshlet.bounds_center = {bounds.center[0], bounds.center[1], bounds.center[2]};
        meshlet.bounds_radius = bounds.radius;
        meshlet.cone_axis = {bounds.cone_axis_s8[0], bounds.cone_axis_s8[1], bounds.cone_axis_s8[2]};
        meshlet.cone_cutoff = bounds.cone_cutoff_s8;
        mesh.meshlets.push_back(meshlet);
    }
    mesh.meshlet_vertices = std::move(meshlet_vertices);
    mesh.meshlet_triangles = std::move(meshlet_triangles);
    mesh.flags |= asset::kCookedMeshFlagsMeshlets;

    // LOD levels are appended after LOD0, so meshlets stay valid: they only
    // reference vertices and indices from the base level.
    return finish_mesh();
}

// --- Source manifest --------------------------------------------------------

struct SourceAsset {
    std::string name;
    std::string type;
    std::string source_input;
    std::filesystem::path source_path;
    std::string source_path_relative;
    AssetId id;
    bool meshlets = true;
    u32 max_vertices = 0;
    std::vector<std::string> dependency_names;

    // Mesh LOD options (type == "mesh"); `lod_configured` records a manifest
    // override so the global CLI defaults only apply when absent.
    LodChainOptions lod;
    bool lod_configured = false;

    // HLOD proxy options (type == "hlod"). The transition screen size is a
    // runtime/handoff concern (G3), so the cooker only records which source
    // level each proxy merges.
    bool hlod = false;
    std::vector<std::string> hlod_sources;
    u32 hlod_lod = 0;

    // Texture options (type == "texture").
    TextureFormatChoice texture_format = TextureFormatChoice::Auto;
    TextureCookOptions texture;
    asset::TextureFormat resolved_texture_format = asset::TextureFormat::Bc7;

    std::vector<SourceFile> files;
    Hash128 source_hash;
    Hash128 key;
};

struct ProjectManifest {
    std::string package;
    std::string platform;
    std::string profile;
    std::vector<SourceAsset> assets;
};

[[nodiscard]] bool valid_asset_name(std::string_view name) {
    if (name.empty() || name.size() > 96 || name == "." || name == "..") {
        return false;
    }
    for (const char character : name) {
        const unsigned char value = static_cast<unsigned char>(character);
        if (std::isalnum(value) == 0 && character != '_' && character != '-' && character != '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] const JsonValue* require_member(const JsonValue& object, std::string_view key,
                                              std::string* error) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        set_error(error, "manifest is missing \"" + std::string(key) + "\"");
    }
    return value;
}

[[nodiscard]] bool read_string(const JsonValue& object, std::string_view key, std::string& output,
                               std::string* error) {
    const JsonValue* value = require_member(object, key, error);
    if (value == nullptr) {
        return false;
    }
    if (!value->is_string()) {
        set_error(error, "\"" + std::string(key) + "\" must be a string");
        return false;
    }
    output = value->string;
    return true;
}

[[nodiscard]] bool read_bool(const JsonValue& object, std::string_view key, bool& output,
                             std::string* error) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        return true;
    }
    if (!value->is_bool()) {
        set_error(error, "\"" + std::string(key) + "\" must be a boolean");
        return false;
    }
    output = value->boolean;
    return true;
}

[[nodiscard]] bool read_u32(const JsonValue& object, std::string_view key, u32& output, std::string* error) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        return true;
    }
    if (!value->is_number() || value->number < 0.0 || value->number > 4294967295.0) {
        set_error(error, "\"" + std::string(key) + "\" must be a non-negative integer");
        return false;
    }
    output = static_cast<u32>(value->number);
    return true;
}

[[nodiscard]] bool read_f32(const JsonValue& object, std::string_view key, f32& output, std::string* error) {
    const JsonValue* value = object.find(key);
    if (value == nullptr) {
        return true;
    }
    if (!value->is_number() || !std::isfinite(value->number)) {
        set_error(error, "\"" + std::string(key) + "\" must be a finite number");
        return false;
    }
    output = static_cast<f32>(value->number);
    return true;
}

bool load_project_manifest(const std::filesystem::path& path, ProjectManifest& manifest, std::string* error) {
    std::vector<u8> bytes;
    if (!read_file(path, bytes, error)) {
        return false;
    }
    const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());

    JsonValue root;
    if (!parse_json(text, root, error)) {
        return false;
    }
    if (!root.is_object()) {
        set_error(error, "manifest root must be an object");
        return false;
    }
    if (!read_string(root, "package", manifest.package, error)) {
        return false;
    }

    const JsonValue* platform = root.find("platform");
    if (platform != nullptr) {
        if (!platform->is_string()) {
            set_error(error, "\"platform\" must be a string");
            return false;
        }
        manifest.platform = platform->string;
    }
    const JsonValue* profile = root.find("profile");
    if (profile != nullptr) {
        if (!profile->is_string()) {
            set_error(error, "\"profile\" must be a string");
            return false;
        }
        manifest.profile = profile->string;
    }

    const JsonValue* assets = require_member(root, "assets", error);
    if (assets == nullptr) {
        return false;
    }
    if (!assets->is_array() || assets->array.empty()) {
        set_error(error, "\"assets\" must be a non-empty array");
        return false;
    }

    std::set<std::string> names;
    const std::filesystem::path root_directory = std::filesystem::absolute(path).parent_path();
    for (const JsonValue& entry : assets->array) {
        if (!entry.is_object()) {
            set_error(error, "every asset must be an object");
            return false;
        }
        SourceAsset asset;
        if (!read_string(entry, "name", asset.name, error) || !read_string(entry, "type", asset.type, error)) {
            return false;
        }
        if (!valid_asset_name(asset.name)) {
            set_error(error, "invalid asset name \"" + asset.name + "\"");
            return false;
        }
        if (!names.insert(fold_ascii(asset.name)).second) {
            set_error(error, "duplicate asset name \"" + asset.name + "\" (names are case-insensitive)");
            return false;
        }
        if (asset.type != "mesh" && asset.type != "texture" && asset.type != "hlod") {
            set_error(error, "asset \"" + asset.name + "\" has unsupported type \"" + asset.type + "\"");
            return false;
        }
        asset.hlod = asset.type == "hlod";
        if (!asset.hlod && !read_string(entry, "source", asset.source_input, error)) {
            return false;
        }

        if (const JsonValue* dependencies = entry.find("dependencies")) {
            if (!dependencies->is_array()) {
                set_error(error, "\"dependencies\" must be an array");
                return false;
            }
            for (const JsonValue& dependency : dependencies->array) {
                if (!dependency.is_string()) {
                    set_error(error, "asset dependencies must be strings");
                    return false;
                }
                asset.dependency_names.push_back(dependency.string);
            }
        }
        if (const JsonValue* meshlets = entry.find("meshlets")) {
            if (!meshlets->is_bool()) {
                set_error(error, "\"meshlets\" must be a boolean");
                return false;
            }
            asset.meshlets = meshlets->boolean;
        }
        if (const JsonValue* max_vertices = entry.find("max_vertices")) {
            if (!max_vertices->is_number() || max_vertices->number < 0.0 ||
                max_vertices->number > 4294967295.0) {
                set_error(error, "\"max_vertices\" must be a non-negative integer");
                return false;
            }
            asset.max_vertices = static_cast<u32>(max_vertices->number);
        }

        if (asset.hlod) {
            const JsonValue* sources = require_member(entry, "sources", error);
            if (sources == nullptr) {
                return false;
            }
            if (!sources->is_array() || sources->array.empty()) {
                set_error(error, "asset \"" + asset.name + "\" sources must be a non-empty array");
                return false;
            }
            for (const JsonValue& source : sources->array) {
                if (!source.is_string() || source.string.empty()) {
                    set_error(error, "asset \"" + asset.name + "\" sources must be asset names");
                    return false;
                }
                asset.hlod_sources.push_back(source.string);
                asset.dependency_names.push_back(source.string);
            }
            if (!read_u32(entry, "lod", asset.hlod_lod, error)) {
                return false;
            }
        } else if (asset.type == "mesh") {
            const auto has = [&](const char* key) { return entry.find(key) != nullptr; };
            asset.lod_configured =
                has("lods") || has("lod_reduction") || has("lod_min_triangles") ||
                has("lod_target_error") || has("lod_min_screen_size") || has("lod_lock_border");
            if (!read_u32(entry, "lods", asset.lod.levels, error) ||
                !read_u32(entry, "lod_reduction", asset.lod.reduction, error) ||
                !read_u32(entry, "lod_min_triangles", asset.lod.min_triangles, error) ||
                !read_f32(entry, "lod_target_error", asset.lod.target_error, error) ||
                !read_f32(entry, "lod_min_screen_size", asset.lod.min_screen_size, error) ||
                !read_bool(entry, "lod_lock_border", asset.lod.lock_border, error)) {
                return false;
            }
            if (asset.lod_configured && !validate_lod_options(asset.lod, error)) {
                const std::string detail = error != nullptr ? *error : std::string("invalid LOD options");
                set_error(error, "asset \"" + asset.name + "\": " + detail);
                return false;
            }
        }

        if (asset.type == "texture") {
            if (const JsonValue* format = entry.find("format")) {
                if (!format->is_string() ||
                    !parse_texture_format_choice(format->string, asset.texture_format)) {
                    set_error(error, "asset \"" + asset.name + "\" has an unknown texture format");
                    return false;
                }
            }
            const bool srgb_explicit = entry.find("srgb") != nullptr;
            if (!read_bool(entry, "srgb", asset.texture.srgb, error) ||
                !read_bool(entry, "normal_map", asset.texture.normal_map, error)) {
                return false;
            }
            if (!srgb_explicit) {
                asset.texture.srgb = !asset.texture.normal_map;
            }
            if (const JsonValue* alpha = entry.find("alpha")) {
                if (!alpha->is_string() || !parse_texture_alpha_choice(alpha->string, asset.texture.alpha)) {
                    set_error(error, "asset \"" + asset.name + "\" has an unknown alpha mode");
                    return false;
                }
            }
            u32 alpha_cutoff = asset.texture.alpha_cutoff;
            if (!read_u32(entry, "alpha_cutoff", alpha_cutoff, error)) {
                return false;
            }
            if (alpha_cutoff > 255) {
                set_error(error, "asset \"" + asset.name + "\" alpha_cutoff must be in 0..255");
                return false;
            }
            asset.texture.alpha_cutoff = static_cast<u8>(alpha_cutoff);
            if (!read_u32(entry, "mips", asset.texture.mips, error)) {
                return false;
            }
            if (asset.texture.mips > asset::kCookedTextureMaxMips) {
                set_error(error, "asset \"" + asset.name + "\" mips must be at most " +
                                     std::to_string(asset::kCookedTextureMaxMips));
                return false;
            }
        }

        asset.id = asset::make_asset_id(asset.name);
        if (!asset.hlod) {
            asset.source_path = root_directory / asset.source_input;
            asset.source_path_relative = generic_relative(asset.source_path, root_directory, error);
            if (asset.source_path_relative.empty()) {
                return false;
            }
        }
        manifest.assets.push_back(std::move(asset));
    }

    return true;
}

// --- Topological order ------------------------------------------------------

bool topological_order(std::vector<SourceAsset>& assets, std::vector<usize>& order, std::string* error) {
    const usize count = assets.size();
    std::map<std::string, usize> by_name;
    for (usize index = 0; index < count; ++index) {
        by_name.emplace(assets[index].name, index);
    }

    std::vector<std::vector<usize>> dependents(count);
    std::vector<u32> indegree(count, 0);
    for (usize index = 0; index < count; ++index) {
        std::set<std::string> unique;
        for (const std::string& name : assets[index].dependency_names) {
            const auto found = by_name.find(name);
            if (found == by_name.end()) {
                set_error(error,
                          "asset \"" + assets[index].name + "\" depends on unknown asset \"" + name + "\"");
                return false;
            }
            if (found->second == index) {
                set_error(error, "asset \"" + assets[index].name + "\" depends on itself");
                return false;
            }
            if (!unique.insert(name).second) {
                continue;
            }
            dependents[found->second].push_back(index);
            ++indegree[index];
        }
        if (assets[index].hlod) {
            for (const std::string& name : assets[index].hlod_sources) {
                const auto found = by_name.find(name);
                if (found == by_name.end() || assets[found->second].type != "mesh") {
                    set_error(error, "HLOD asset \"" + assets[index].name + "\" source \"" + name +
                                         "\" is not a mesh asset");
                    return false;
                }
            }
        }
    }

    std::map<std::string, usize> ready;
    for (usize index = 0; index < count; ++index) {
        if (indegree[index] == 0) {
            ready.emplace(assets[index].name, index);
        }
    }

    order.clear();
    while (!ready.empty()) {
        const auto current = ready.begin();
        const usize index = current->second;
        ready.erase(current);
        order.push_back(index);
        for (const usize dependent : dependents[index]) {
            if (--indegree[dependent] == 0) {
                ready.emplace(assets[dependent].name, dependent);
            }
        }
    }

    if (order.size() != count) {
        set_error(error, "asset dependency graph contains a cycle");
        return false;
    }
    return true;
}

// --- Incremental cache ------------------------------------------------------

struct CacheEntry {
    Hash128 key;
    u32 version = kCookerVersion;
    std::vector<ProductInfo> products;
};

using CacheMap = std::map<AssetId, CacheEntry>;

class BinaryWriter {
public:
    void write_u32(u32 value) {
        for (u32 index = 0; index < 4; ++index) {
            bytes_.push_back(static_cast<u8>(value >> (index * 8)));
        }
    }
    void write_u64(u64 value) {
        for (u32 index = 0; index < 8; ++index) {
            bytes_.push_back(static_cast<u8>(value >> (index * 8)));
        }
    }
    void write_hash(const Hash128& value) {
        write_u64(value.hi);
        write_u64(value.lo);
    }
    void write_string(const std::string& value) {
        write_u32(static_cast<u32>(value.size()));
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    [[nodiscard]] std::vector<u8> take() { return std::move(bytes_); }

private:
    std::vector<u8> bytes_;
};

class BinaryReader {
public:
    BinaryReader(std::span<const u8> bytes) : bytes_(bytes) {}

    bool read_u32(u32& value) {
        if (!have(4)) {
            return false;
        }
        value = 0;
        for (u32 index = 0; index < 4; ++index) {
            value |= static_cast<u32>(bytes_[position_ + index]) << (index * 8);
        }
        position_ += 4;
        return true;
    }
    bool read_u64(u64& value) {
        if (!have(8)) {
            return false;
        }
        value = 0;
        for (u32 index = 0; index < 8; ++index) {
            value |= static_cast<u64>(bytes_[position_ + index]) << (index * 8);
        }
        position_ += 8;
        return true;
    }
    bool read_hash(Hash128& value) { return read_u64(value.hi) && read_u64(value.lo); }
    bool read_string(std::string& value) {
        u32 length = 0;
        if (!read_u32(length) || length > 64u * 1024u || !have(length)) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(bytes_.data() + position_), length);
        position_ += length;
        return true;
    }
    [[nodiscard]] bool done() const { return position_ == bytes_.size(); }
    [[nodiscard]] usize remaining() const { return bytes_.size() - position_; }

private:
    [[nodiscard]] bool have(usize count) {
        if (count > bytes_.size() - position_) {
            return false;
        }
        return true;
    }

    std::span<const u8> bytes_;
    usize position_ = 0;
};

bool load_cache(const std::filesystem::path& path, CacheMap& cache) {
    std::vector<u8> bytes;
    std::string ignored;
    if (!read_file(path, bytes, &ignored)) {
        return false;
    }
    if (bytes.size() < 16 || std::memcmp(bytes.data(), kStateMagic, 8) != 0) {
        return false;
    }
    if (bytes.size() > kMaxStateBytes) {
        return false;
    }
    BinaryReader reader(std::span<const u8>(bytes).subspan(8));
    u32 version = 0;
    u32 count = 0;
    if (!reader.read_u32(version) || version != kStateVersion || !reader.read_u32(count)) {
        return false;
    }
    // Every entry needs at least id(16) + key(16) + version(4) + product count(4).
    if (count > bytes.size() / 40) {
        return false;
    }
    cache.clear();
    for (u32 index = 0; index < count; ++index) {
        AssetId id;
        CacheEntry entry;
        u32 product_count = 0;
        if (!reader.read_u64(id.hi) || !reader.read_u64(id.lo) || !reader.read_hash(entry.key) ||
            !reader.read_u32(entry.version) || !reader.read_u32(product_count)) {
            return false;
        }
        if (!id.valid() || product_count > reader.remaining() / 40 ||
            !cache.emplace(id, CacheEntry{}).second) {
            return false;
        }
        entry.products.reserve(product_count);
        std::set<std::string> paths;
        for (u32 product_index = 0; product_index < product_count; ++product_index) {
            ProductInfo product;
            u32 kind = 0;
            u32 codec = 0;
            if (!reader.read_u32(kind) || !reader.read_u32(product.sub) || !reader.read_u32(codec) ||
                !reader.read_u64(product.size) || !reader.read_hash(product.hash) ||
                !reader.read_string(product.path)) {
                return false;
            }
            const bool known_kind =
                kind == static_cast<u32>(ProductKind::Mesh) ||
                kind == static_cast<u32>(ProductKind::Texture) ||
                kind == static_cast<u32>(ProductKind::Strata) ||
                kind == static_cast<u32>(ProductKind::GlintCards) ||
                kind == static_cast<u32>(ProductKind::VirtualTexture);
            const bool known_sub =
                kind == static_cast<u32>(ProductKind::VirtualTexture)
                    ? product.sub <= asset::kVtexProductSubAstc4x4
                    : product.sub == 0;
            if (!known_kind || !known_sub || codec > 2 || product.size == 0 ||
                product.size > kMaxCachedProductBytes || !valid_product_path(product.path) ||
                !paths.insert(product.path).second) {
                return false;
            }
            product.kind = static_cast<ProductKind>(kind);
            product.codec = static_cast<u8>(codec);
            entry.products.push_back(std::move(product));
        }
        cache[id] = std::move(entry);
    }
    return reader.done();
}

bool save_cache(const std::filesystem::path& path, const CacheMap& cache, std::string* error) {
    BinaryWriter writer;
    writer.write_u32(kStateVersion);
    writer.write_u32(static_cast<u32>(cache.size()));
    for (const auto& [id, entry] : cache) {
        writer.write_u64(id.hi);
        writer.write_u64(id.lo);
        writer.write_hash(entry.key);
        writer.write_u32(entry.version);
        writer.write_u32(static_cast<u32>(entry.products.size()));
        for (const ProductInfo& product : entry.products) {
            writer.write_u32(static_cast<u32>(product.kind));
            writer.write_u32(product.sub);
            writer.write_u32(product.codec);
            writer.write_u64(product.size);
            writer.write_hash(product.hash);
            writer.write_string(product.path);
        }
    }
    // The magic is written as two u32 fields by the reader, so prepend it as
    // raw bytes through a small wrapper vector.
    std::vector<u8> bytes(kStateMagic, kStateMagic + 8);
    std::vector<u8> body = writer.take();
    bytes.insert(bytes.end(), body.begin(), body.end());
    return write_file_atomic(path, bytes, error);
}

[[nodiscard]] bool product_valid(const std::filesystem::path& output, const ProductInfo& product) {
    std::filesystem::path path;
    std::string ignored;
    if (!resolve_output_path(output, product.path, path, &ignored)) {
        return false;
    }
    std::vector<u8> bytes;
    if (!read_file(path, bytes, &ignored)) {
        return false;
    }
    // Never trust the cached hash: recompute it from the bytes on disk.
    return bytes.size() == product.size && asset::hash128(bytes) == product.hash;
}

// The cooked manifest is the publish list. After it commits, delete products
// left behind by assets dropped from the project so the next `whale_pak pack`
// cannot pick them up with a path-derived id. Only the cooker's own product
// directories and extensions are pruned; unrelated files stay untouched.
[[nodiscard]] bool prune_unlisted_products(const std::filesystem::path& output,
                                           const asset::CookedManifest& manifest,
                                           std::string* error) {
    std::set<std::string> listed;
    for (const ManifestAsset& asset : manifest.assets) {
        for (const ProductInfo& product : asset.products) {
            listed.insert(product.path);
        }
    }
    std::error_code code;
    std::vector<std::filesystem::path> stale;
    std::filesystem::recursive_directory_iterator iterator(
        output, std::filesystem::directory_options::skip_permission_denied, code);
    const std::filesystem::recursive_directory_iterator end;
    while (!code && iterator != end) {
        if (iterator->is_regular_file(code)) {
            const std::string relative =
                iterator->path().lexically_relative(output).generic_string();
            const usize slash = relative.find('/');
            const std::string directory =
                slash == std::string::npos ? std::string() : relative.substr(0, slash);
            const bool managed_directory = directory == "meshes" || directory == "textures" ||
                                           directory == "strata" || directory == "glint" ||
                                           directory == "vtex";
            const std::string extension = iterator->path().extension().string();
            const bool managed_extension = extension == ".kmesh" || extension == ".ktex" ||
                                           extension == ".kstrata" || extension == ".kcards" ||
                                           extension == ".kvtex";
            if (managed_directory && managed_extension && !listed.contains(relative)) {
                stale.push_back(iterator->path());
            }
        }
        code.clear();
        iterator.increment(code);
    }
    if (code) {
        set_error(error, "failed to scan the cooked output: " + code.message());
        return false;
    }
    for (const std::filesystem::path& path : stale) {
        code.clear();
        std::filesystem::remove(path, code);
        if (code) {
            set_error(error, "failed to prune stale product " + path.string() + ": " +
                                 code.message());
            return false;
        }
    }
    return true;
}

[[nodiscard]] Hash128 asset_key(const SourceAsset& asset, const std::string& platform,
                                const std::string& profile, const std::vector<SourceAsset>& assets,
                                bool virtual_textures, bool vtex_astc) {
    Hasher hasher;
    hasher.update(std::string_view("whale-cook-key-v2"));
    hasher.update_u32(kCookerVersion);
    hasher.update(platform);
    hasher.update(profile);
    hasher.update(asset.type);
    if (asset.type == "texture") {
        hasher.update(texture_format_choice_name(asset.texture_format));
        hasher.update_u32(static_cast<u32>(asset.resolved_texture_format));
        hasher.update_u32(asset.texture.srgb ? 1 : 0);
        hasher.update_u32(asset.texture.normal_map ? 1 : 0);
        hasher.update_u32(static_cast<u32>(asset.texture.alpha));
        hasher.update_u32(asset.texture.alpha_cutoff);
        hasher.update_u32(asset.texture.mips);
        hasher.update_u32(virtual_textures ? 1 : 0);
        hasher.update_u32(vtex_astc ? 1 : 0);
    } else {
        hasher.update_u32(asset.meshlets ? 1 : 0);
        hasher.update_u32(asset.max_vertices);
        hasher.update_u32(asset.lod.levels);
        hasher.update_u32(asset.lod.reduction);
        hasher.update_u32(asset.lod.min_triangles);
        hasher.update_u32(asset.lod.lock_border ? 1 : 0);
        // Hash the float bits so equal options hash equally on every host.
        u32 error_bits = 0;
        u32 screen_bits = 0;
        std::memcpy(&error_bits, &asset.lod.target_error, sizeof(error_bits));
        std::memcpy(&screen_bits, &asset.lod.min_screen_size, sizeof(screen_bits));
        hasher.update_u32(error_bits);
        hasher.update_u32(screen_bits);
        if (asset.hlod) {
            hasher.update_u32(asset.hlod_lod);
            hasher.update_u64(asset.hlod_sources.size());
            for (const std::string& name : asset.hlod_sources) {
                hasher.update(name);
            }
        }
    }
    hasher.update_hash(asset.source_hash);

    std::vector<std::string> names = asset.dependency_names;
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    hasher.update_u64(names.size());
    for (const std::string& name : names) {
        const auto found = std::find_if(assets.begin(), assets.end(),
                                        [&](const SourceAsset& candidate) { return candidate.name == name; });
        if (found != assets.end()) {
            hasher.update_u64(found->key.hi);
            hasher.update_u64(found->key.lo);
        }
    }
    return hasher.finish();
}

} // namespace

bool cook_gltf_mesh(const std::filesystem::path& source, const std::filesystem::path& source_root,
                    const MeshCookOptions& options, asset::CookedMesh& mesh,
                    std::vector<SourceFile>& dependencies, std::string* error) {
    if (!discover_gltf_dependencies(source, source_root, dependencies, error)) {
        return false;
    }

    asset::Model model;
    if (!asset::load_gltf(source, model, error)) {
        return false;
    }
    return cook_mesh_from_model(model, options, mesh, error);
}

CookResult cook(const CookOptions& options) {
    CookResult result;

    ProjectManifest project;
    if (!load_project_manifest(options.manifest, project, &result.error)) {
        return result;
    }

    const std::string platform =
        options.platform != "any" ? options.platform : (project.platform.empty() ? "any" : project.platform);
    const std::string profile = options.profile != "default"
                                    ? options.profile
                                    : (project.profile.empty() ? "default" : project.profile);

    TextureFormatChoice cli_texture_format = TextureFormatChoice::Auto;
    if (!parse_texture_format_choice(options.texture_format, cli_texture_format)) {
        result.error = "unknown --texture-format value \"" + options.texture_format + "\"";
        return result;
    }

    for (SourceAsset& asset : project.assets) {
        if (asset.type == "texture") {
            if (asset.texture_format == TextureFormatChoice::Auto) {
                asset.texture_format = cli_texture_format;
            }
            if (asset.texture.mips == 0) {
                asset.texture.mips = options.texture_mips;
            }
            if (!resolve_texture_format(asset.texture_format, asset.texture.normal_map, platform,
                                        asset.resolved_texture_format, &result.error)) {
                result.error = "asset \"" + asset.name + "\": " + result.error;
                return result;
            }
            if (!discover_file_dependency(asset.source_path,
                                          std::filesystem::absolute(options.manifest).parent_path(),
                                          asset.files, &result.error)) {
                result.error = "asset \"" + asset.name + "\": " + result.error;
                return result;
            }
        } else if (asset.hlod) {
            // The proxy derives its LOD chain from the global defaults; the
            // manifest only picks which source level to merge.
            asset.lod = options.lods;
        } else {
            if (asset.meshlets) {
                asset.meshlets = options.meshlets;
            }
            if (asset.max_vertices == 0) {
                asset.max_vertices = options.max_vertices;
            }
            if (!asset.lod_configured) {
                asset.lod = options.lods;
            }
            if (!discover_gltf_dependencies(asset.source_path,
                                            std::filesystem::absolute(options.manifest).parent_path(),
                                            asset.files, &result.error)) {
                result.error = "asset \"" + asset.name + "\": " + result.error;
                return result;
            }
        }
        asset.source_hash = combined_source_hash(asset.files);
    }

    std::vector<usize> order;
    if (!topological_order(project.assets, order, &result.error)) {
        return result;
    }

    // Compute dependency-aware keys in topological order.
    for (const usize index : order) {
        project.assets[index].key =
            asset_key(project.assets[index], platform, profile, project.assets,
                      options.virtual_textures,
                      options.vtex_astc && astc_encoder_available());
    }

    const std::filesystem::path output = std::filesystem::absolute(options.output);
    CacheMap cache;
    if (!options.force) {
        if (!load_cache(output / ".whalecook-state", cache)) {
            cache.clear();
        }
    }

    asset::CookedManifest manifest;
    manifest.package = project.package;
    manifest.platform = platform;
    manifest.profile = profile;
    manifest.cooker = std::string("whale_cook ") + kCookerVersionString;
    manifest.assets.reserve(project.assets.size());

    CacheMap next_cache;
    // HLOD proxies merge the LOD0 (or requested level) of already-cooked mesh
    // assets. Keeping them in memory avoids re-parsing products within a run;
    // cache hits are loaded once from disk above.
    std::map<std::string, asset::CookedMesh> cooked_meshes;

    for (const usize index : order) {
        SourceAsset& asset = project.assets[index];
        const bool is_texture = asset.type == "texture";
        const ProductKind product_kind = is_texture ? ProductKind::Texture : ProductKind::Mesh;
        const std::string product_path =
            (is_texture ? "textures/" : "meshes/") + asset.name + (is_texture ? ".ktex" : ".kmesh");
        CookedAssetInfo info;
        info.name = asset.name;
        info.product_path = product_path;

        asset::CookedMesh cached_mesh;
        bool cached_mesh_valid = false;
        const auto cached = cache.find(asset.id);
        bool valid = false;
        if (!options.force && cached != cache.end() && cached->second.version == kCookerVersion &&
            cached->second.key == asset.key && !cached->second.products.empty() &&
            cached->second.products.front().kind == product_kind &&
            cached->second.products.front().sub == 0 &&
            cached->second.products.front().path == product_path) {
            valid = true;
            for (const ProductInfo& cached_product : cached->second.products) {
                if (!product_valid(output, cached_product)) {
                    valid = false;
                    break;
                }
            }
            if (valid && !is_texture) {
                if (!asset::load_cooked_mesh(output / product_path, cached_mesh, &result.error)) {
                    valid = false;
                } else {
                    cached_mesh_valid = true;
                    const bool wants_strata =
                        options.clusters && cached_mesh.indices.size() / 3 >= options.strata_min_triangles;
                    const std::string strata_path = "strata/" + asset.name + ".kstrata";
                    const std::string cards_path = "glint/" + asset.name + ".kcards";
                    const usize strata_index = 1;
                    const bool has_strata = cached->second.products.size() > strata_index &&
                                            cached->second.products[strata_index].kind ==
                                                ProductKind::Strata &&
                                            cached->second.products[strata_index].path == strata_path;
                    const usize cards_index = has_strata ? 2 : 1;
                    const bool has_cards = cached->second.products.size() > cards_index &&
                                           cached->second.products[cards_index].kind ==
                                               ProductKind::GlintCards &&
                                           cached->second.products[cards_index].path == cards_path;
                    if (has_strata != wants_strata || has_cards != options.glint_cards) {
                        valid = false;
                    }
                }
            }
            if (valid) {
                info.skipped = true;
                info.product_hash = cached->second.products.front().hash;
                result.skipped_assets++;
            }
        }

        ProductInfo product;
        std::vector<ProductInfo> published_products;
        if (valid) {
            product = cached->second.products.front();
            published_products = cached->second.products;
            if (cached_mesh_valid) {
                cooked_meshes.emplace(asset.name, std::move(cached_mesh));
            }
        } else {
            if (options.verbose) {
                std::printf("cook %s <- %s\n", asset.name.c_str(),
                            asset.hlod ? "<hlod>" : asset.source_path_relative.c_str());
            }
            std::vector<u8> bytes;
            std::vector<u8> vtex_bytes;
            std::vector<u8> vtex_astc_bytes;
            std::vector<u8> card_bytes;
            asset::StrataAsset strata_asset;
            bool have_strata = false;
            if (is_texture) {
                if (options.vtex_astc && !astc_encoder_available()) {
                    std::printf("vtex astc: encoder is not enabled in this build "
                                "(-DWHALE_BUILD_ASTC=ON); emitting BC7 only\n");
                }
                asset::CookedTexture texture;
                std::vector<SourceFile> dependencies;
                if (!cook_texture_source(
                        asset.source_path, std::filesystem::absolute(options.manifest).parent_path(),
                        asset.resolved_texture_format, asset.texture, texture, dependencies, &result.error)) {
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                bytes = asset::encode_cooked_texture(texture, &result.error);
                if (bytes.empty()) {
                    if (result.error.empty()) {
                        result.error = "failed to encode the cooked texture";
                    }
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                if (options.virtual_textures && asset.resolved_texture_format == asset::TextureFormat::Bc7 &&
                    texture.width >= asset::kVtexPageSize && texture.height >= asset::kVtexPageSize) {
                    const u32 full_mips = asset::texture_mip_count(texture.width, texture.height);
                    if (texture.mips.size() != full_mips) {
                        if (options.verbose) {
                            std::printf("vtex skip %s: a full mip chain is required\n", asset.name.c_str());
                        }
                    } else {
                        asset::VtexBuildResult vtex;
                        if (!asset::build_virtual_texture(texture, vtex, &result.error)) {
                            result.error = "asset \"" + asset.name + "\": " + result.error;
                            return result;
                        }
                        vtex_bytes = std::move(vtex.bytes);
                    }
                }
                // Optional ASTC sibling. It is a second cook of the source at
                // 4x4 blocks, so it only runs when explicitly requested and an
                // ASTC encoder is compiled in. The BC7 product above is the
                // runtime fallback when the device lacks ASTC.
                if (options.virtual_textures && options.vtex_astc && astc_encoder_available() &&
                    texture.width >= asset::kVtexPageSize && texture.height >= asset::kVtexPageSize) {
                    asset::CookedTexture astc_texture;
                    std::vector<SourceFile> astc_dependencies;
                    const u32 full_mips = asset::texture_mip_count(texture.width, texture.height);
                    if (!cook_texture_source(asset.source_path,
                                             std::filesystem::absolute(options.manifest).parent_path(),
                                             asset::TextureFormat::Astc4x4, asset.texture, astc_texture,
                                             astc_dependencies, &result.error)) {
                        result.error = "asset \"" + asset.name + "\": ASTC sibling: " + result.error;
                        return result;
                    }
                    if (astc_texture.mips.size() != full_mips) {
                        if (options.verbose) {
                            std::printf("vtex astc skip %s: a full mip chain is required\n",
                                        asset.name.c_str());
                        }
                    } else {
                        asset::VtexBuildResult astc_vtex;
                        if (!asset::build_virtual_texture(astc_texture, astc_vtex, &result.error)) {
                            result.error = "asset \"" + asset.name + "\": " + result.error;
                            return result;
                        }
                        vtex_astc_bytes = std::move(astc_vtex.bytes);
                    }
                }
            } else if (asset.hlod) {
                std::vector<HlodSource> sources;
                sources.reserve(asset.hlod_sources.size());
                for (const std::string& name : asset.hlod_sources) {
                    const auto found = cooked_meshes.find(name);
                    if (found == cooked_meshes.end()) {
                        result.error = "asset \"" + asset.name + "\": source \"" + name +
                                       "\" was not cooked before the proxy";
                        return result;
                    }
                    HlodSource source;
                    source.mesh = &found->second;
                    source.lod = asset.hlod_lod;
                    sources.push_back(source);
                }
                HlodMergeOptions merge_options;
                merge_options.build_lods = asset.lod.levels > 1;
                merge_options.lods = asset.lod;
                CookedMesh proxy;
                if (!merge_hlod_proxy(sources, merge_options, proxy, &result.error)) {
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                if (options.clusters &&
                    proxy.indices.size() / 3 >= options.strata_min_triangles) {
                    if (!asset::build_cluster_hierarchy(proxy, strata_asset, {}, &result.error)) {
                        result.error = "asset \"" + asset.name + "\": " + result.error;
                        return result;
                    }
                    have_strata = true;
                }
                bytes = asset::encode_cooked_mesh(proxy);
                if (options.glint_cards) {
                    const asset::GlintCardSet cards = asset::generate_glint_cards(proxy);
                    card_bytes = asset::encode_glint_cards(cards, &result.error);
                    if (card_bytes.empty()) {
                        result.error = "asset \"" + asset.name + "\": " + result.error;
                        return result;
                    }
                }
            } else {
                CookedMesh mesh;
                std::vector<SourceFile> dependencies;
                MeshCookOptions mesh_options;
                mesh_options.meshlets = asset.meshlets;
                mesh_options.max_vertices = asset.max_vertices;
                mesh_options.lods = asset.lod;
                if (!cook_gltf_mesh(asset.source_path,
                                    std::filesystem::absolute(options.manifest).parent_path(), mesh_options,
                                    mesh, dependencies, &result.error)) {
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                if (options.clusters && mesh.indices.size() / 3 >= options.strata_min_triangles) {
                    if (!asset::build_cluster_hierarchy(mesh, strata_asset, {}, &result.error)) {
                        result.error = "asset \"" + asset.name + "\": " + result.error;
                        return result;
                    }
                    have_strata = true;
                }
                bytes = asset::encode_cooked_mesh(mesh);
                if (options.glint_cards) {
                    const asset::GlintCardSet cards = asset::generate_glint_cards(mesh);
                    card_bytes = asset::encode_glint_cards(cards, &result.error);
                    if (card_bytes.empty()) {
                        result.error = "asset \"" + asset.name + "\": " + result.error;
                        return result;
                    }
                }
                cooked_meshes.emplace(asset.name, std::move(mesh));
            }
            const std::filesystem::path product_file = output / product_path;
            if (!write_file_atomic(product_file, bytes, &result.error)) {
                result.error = "asset \"" + asset.name + "\": " + result.error;
                return result;
            }
            product.kind = product_kind;
            product.sub = 0;
            product.codec = 0;
            product.size = bytes.size();
            product.hash = asset::hash128(bytes);
            product.path = product_path;
            info.product_hash = product.hash;
            published_products.push_back(product);

            if (!vtex_bytes.empty()) {
                const std::string vtex_path = "vtex/" + asset.name + ".kvtex";
                if (!write_file_atomic(output / vtex_path, vtex_bytes, &result.error)) {
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                ProductInfo vtex_product;
                vtex_product.kind = ProductKind::VirtualTexture;
                vtex_product.sub = asset::kVtexProductSubBc7;
                vtex_product.codec = 0;
                vtex_product.size = vtex_bytes.size();
                vtex_product.hash = asset::hash128(vtex_bytes);
                vtex_product.path = vtex_path;
                published_products.push_back(std::move(vtex_product));
            }

            if (!vtex_astc_bytes.empty()) {
                const std::string astc_path = "vtex/" + asset.name + ".astc.kvtex";
                if (!write_file_atomic(output / astc_path, vtex_astc_bytes, &result.error)) {
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                ProductInfo astc_product;
                astc_product.kind = ProductKind::VirtualTexture;
                astc_product.sub = asset::kVtexProductSubAstc4x4;
                astc_product.codec = 0;
                astc_product.size = vtex_astc_bytes.size();
                astc_product.hash = asset::hash128(vtex_astc_bytes);
                astc_product.path = astc_path;
                published_products.push_back(std::move(astc_product));
            }

            if (have_strata) {
                const std::string strata_path = "strata/" + asset.name + ".kstrata";
                const std::vector<u8> strata_bytes = asset::encode_strata(strata_asset);
                if (strata_bytes.empty() ||
                    !write_file_atomic(output / strata_path, strata_bytes, &result.error)) {
                    if (result.error.empty()) {
                        result.error = "failed to encode the Strata product";
                    }
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                ProductInfo strata_product;
                strata_product.kind = ProductKind::Strata;
                strata_product.sub = 0;
                strata_product.codec = 0;
                strata_product.size = strata_bytes.size();
                strata_product.hash = asset::hash128(strata_bytes);
                strata_product.path = strata_path;
                published_products.push_back(std::move(strata_product));
            }
            if (!card_bytes.empty()) {
                const std::string cards_path = "glint/" + asset.name + ".kcards";
                if (!write_file_atomic(output / cards_path, card_bytes, &result.error)) {
                    result.error = "asset \"" + asset.name + "\": " + result.error;
                    return result;
                }
                ProductInfo cards_product;
                cards_product.kind = ProductKind::GlintCards;
                cards_product.sub = 0;
                cards_product.codec = 0;
                cards_product.size = card_bytes.size();
                cards_product.hash = asset::hash128(card_bytes);
                cards_product.path = cards_path;
                published_products.push_back(std::move(cards_product));
            }
            result.cooked_assets++;
        }

        CacheEntry entry;
        entry.key = asset.key;
        entry.version = kCookerVersion;
        entry.products = published_products;
        next_cache.emplace(asset.id, entry);

        ManifestAsset manifest_asset;
        manifest_asset.id = asset.id;
        manifest_asset.name = asset.name;
        manifest_asset.source = asset.source_path_relative;
        manifest_asset.source_size = asset.files.empty() ? 0 : asset.files.front().size;
        manifest_asset.source_hash = asset.source_hash;
        manifest_asset.importer = is_texture ? "texture" : (asset.hlod ? "hlod" : "gltf");
        manifest_asset.importer_version = kCookerVersion;
        const bool has_vtex_product =
            std::any_of(published_products.begin(), published_products.end(),
                        [](const ProductInfo& product) {
                            return product.kind == ProductKind::VirtualTexture;
                        });
        if (is_texture) {
            manifest_asset.flags = (asset.texture.srgb ? asset::kTextureFlagSrgb : 0U) |
                                   (asset.texture.normal_map ? asset::kTextureFlagNormalMap : 0U) |
                                   (has_vtex_product ? asset::kManifestAssetFlagVirtualTexture : 0U);
        } else {
            const bool has_strata_product =
                std::any_of(published_products.begin(), published_products.end(),
                            [](const ProductInfo& info) {
                                return info.kind == ProductKind::Strata;
                            });
            manifest_asset.flags =
                ((asset.meshlets && !asset.hlod) ? asset::kManifestAssetFlagMeshlets : 0U) |
                (asset.hlod ? asset::kManifestAssetFlagHlod : 0U) |
                (has_strata_product ? asset::kManifestAssetFlagClusters : 0U);
        }
        manifest_asset.products = published_products;
        for (usize file_index = 1; file_index < asset.files.size(); ++file_index) {
            asset::SourceDependency dependency;
            dependency.path = asset.files[file_index].path;
            dependency.size = asset.files[file_index].size;
            dependency.hash = asset.files[file_index].hash;
            manifest_asset.source_dependencies.push_back(std::move(dependency));
        }
        std::vector<std::string> dependency_names = asset.dependency_names;
        std::sort(dependency_names.begin(), dependency_names.end());
        dependency_names.erase(std::unique(dependency_names.begin(), dependency_names.end()),
                               dependency_names.end());
        for (const std::string& name : dependency_names) {
            const auto found =
                std::find_if(project.assets.begin(), project.assets.end(),
                             [&](const SourceAsset& candidate) { return candidate.name == name; });
            if (found != project.assets.end()) {
                const ProductKind dependency_kind =
                    found->type == "texture" ? ProductKind::Texture : ProductKind::Mesh;
                manifest_asset.dependencies.push_back(asset::AssetDependency{found->id, dependency_kind, 0});
            }
        }
        manifest.assets.push_back(std::move(manifest_asset));
        result.order.push_back(asset.name);
        result.assets.push_back(std::move(info));
    }

    const std::vector<u8> manifest_bytes = asset::encode_manifest(manifest, &result.error);
    if (manifest_bytes.empty()) {
        if (result.error.empty()) {
            result.error = "failed to encode the cooked manifest";
        }
        return result;
    }
    if (!write_file_atomic(output / "manifest.whalebin", manifest_bytes, &result.error)) {
        return result;
    }
    if (!save_cache(output / ".whalecook-state", next_cache, &result.error)) {
        return result;
    }
    // Manifest and cache are committed; now remove products no longer listed.
    if (!prune_unlisted_products(output, manifest, &result.error)) {
        return result;
    }

    result.manifest_hash = asset::hash128(manifest_bytes);

    Hasher output_hasher;
    output_hasher.update(std::string_view("whale-cook-output-v1"));
    output_hasher.update_u64(manifest_bytes.size());
    output_hasher.update(manifest_bytes);
    for (const ManifestAsset& manifest_asset : manifest.assets) {
        for (const ProductInfo& product : manifest_asset.products) {
            output_hasher.update(product.path);
            std::filesystem::path product_file;
            if (!resolve_output_path(output, product.path, product_file, &result.error)) {
                return result;
            }
            std::vector<u8> bytes;
            if (!read_file(product_file, bytes, &result.error)) {
                return result;
            }
            output_hasher.update_u64(bytes.size());
            output_hasher.update(bytes);
        }
    }
    result.output_hash = output_hasher.finish();
    result.ok = true;
    return result;
}

} // namespace whale::cooker
