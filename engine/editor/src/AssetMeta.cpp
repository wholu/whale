#include "whale/editor/AssetMeta.h"

#include "whale/core/AtomicFile.h"

#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace whale::editor {
namespace {

std::string percent_encode(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const unsigned char character : value) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '.' ||
                          character == '_' || character == '-' || character == '/' ||
                          character == '\\' || character == ':';
        if (safe) {
            out.push_back(static_cast<char>(character));
        } else {
            char encoded[4] = {};
            std::snprintf(encoded, sizeof(encoded), "%%%02X", character);
            out.append(encoded, 3);
        }
    }
    return out;
}

bool percent_decode(std::string_view value, std::string& out) {
    out.clear();
    out.reserve(value.size());
    for (usize index = 0; index < value.size(); ++index) {
        if (value[index] != '%') {
            out.push_back(value[index]);
            continue;
        }
        if (index + 2 >= value.size()) {
            return false;
        }
        const auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        };
        const int high = hex(value[index + 1]);
        const int low = hex(value[index + 2]);
        if (high < 0 || low < 0) {
            return false;
        }
        out.push_back(static_cast<char>((high << 4) | low));
        index += 2;
    }
    return true;
}

std::string hash_to_text(const asset::Hash128& hash) {
    return hash.hex();
}

bool parse_hash(std::string_view text, asset::Hash128& hash) {
    if (text.size() != 32) {
        return false;
    }
    const auto parse_part = [](std::string_view part, u64& output) {
        const auto result = std::from_chars(part.data(), part.data() + part.size(), output, 16);
        return result.ec == std::errc{} && result.ptr == part.data() + part.size();
    };
    asset::Hash128 parsed;
    if (!parse_part(text.substr(0, 16), parsed.hi) || !parse_part(text.substr(16, 16), parsed.lo)) {
        return false;
    }
    hash = parsed;
    return true;
}

bool parse_u64(std::string_view text, u64& value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool parse_u32(std::string_view text, u32& value) {
    u64 wide = 0;
    if (!parse_u64(text, wide) || wide > 0xFFFFFFFFULL) {
        return false;
    }
    value = static_cast<u32>(wide);
    return true;
}

bool parse_bool(std::string_view text, bool& value) {
    if (text == "1" || text == "true") {
        value = true;
        return true;
    }
    if (text == "0" || text == "false") {
        value = false;
        return true;
    }
    return false;
}

bool parse_f32(std::string_view text, f32& value) {
    std::string owned(text);
    char* end = nullptr;
    const f32 parsed = std::strtof(owned.c_str(), &end);
    if (end != owned.c_str() + owned.size()) {
        return false;
    }
    value = parsed;
    return true;
}

bool parse_vec4(std::string_view text, Vec4& value) {
    std::array<f32, 4> parts{};
    usize start = 0;
    for (usize index = 0; index < parts.size(); ++index) {
        const usize comma = text.find(',', start);
        const usize end = comma == std::string_view::npos ? text.size() : comma;
        if (!parse_f32(text.substr(start, end - start), parts[index])) {
            return false;
        }
        if (index + 1 < parts.size() && comma == std::string_view::npos) {
            return false;
        }
        start = end + 1;
    }
    value = Vec4{parts[0], parts[1], parts[2], parts[3]};
    return true;
}

bool parse_product(std::string_view text, AssetProduct& product) {
    const usize first = text.find('|');
    if (first == std::string_view::npos) {
        return false;
    }
    const usize second = text.find('|', first + 1);
    if (second == std::string_view::npos) {
        return false;
    }
    if (!percent_decode(text.substr(0, first), product.path)) {
        return false;
    }
    if (!parse_hash(text.substr(first + 1, second - first - 1), product.hash)) {
        return false;
    }
    return parse_u64(text.substr(second + 1), product.size);
}

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

// Counters are relaxed atomics and only move while the opt-in gate is on, so
// the legacy path cannot perturb them. commit
// Whale stages into a local AssetMeta
// and commits once because it has no transaction object for sidecars.
void note_preserved_rejection() noexcept {
    if (asset_meta_transactional_enabled()) {
        asset_meta_transaction_detail::preserved_rejections_counter().fetch_add(
            1, std::memory_order_relaxed);
    }
}

void note_committed_load() noexcept {
    if (asset_meta_transactional_enabled()) {
        asset_meta_transaction_detail::committed_loads_counter().fetch_add(
            1, std::memory_order_relaxed);
    }
}

void note_file_rejection() noexcept {
    if (asset_meta_transactional_enabled()) {
        asset_meta_transaction_detail::file_rejections_counter().fetch_add(
            1, std::memory_order_relaxed);
    }
}

} // namespace

bool hash_source_file(const std::filesystem::path& path, asset::Hash128& hash, u64& size,
                      std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        set_error(error, "cannot open '" + path.string() + "'");
        return false;
    }
    asset::Hasher hasher;
    std::array<u8, 64 * 1024> buffer{};
    size = 0;
    while (file) {
        file.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = file.gcount();
        if (count > 0) {
            hasher.update(std::span<const u8>(buffer.data(), static_cast<usize>(count)));
            size += static_cast<u64>(count);
        }
    }
    if (!file.eof() && file.fail()) {
        set_error(error, "failed while reading '" + path.string() + "'");
        return false;
    }
    hash = hasher.finish();
    return true;
}

std::string serialize_asset_meta(const AssetMeta& meta) {
    std::string out;
    out += std::string(kAssetMetaMagic) + " " + std::to_string(meta.version) + "\n";
    out += "name=" + percent_encode(meta.name) + "\n";
    out += "id=" + asset::asset_id_to_string(meta.id) + "\n";
    out += "source=" + percent_encode(meta.source_path) + "\n";
    out += "staged=" + percent_encode(meta.staged_path) + "\n";
    out += "content_hash=" + hash_to_text(meta.content_hash) + "\n";
    out += "source_size=" + std::to_string(meta.source_size) + "\n";
    out += "importer=" + percent_encode(meta.importer) + "\n";
    out += "importer_version=" + std::to_string(meta.importer_version) + "\n";
    out += "options_hash=" + hash_to_text(meta.options_hash) + "\n";
    out += "option.texture.srgb=" + std::string(meta.options.texture.srgb ? "1" : "0") + "\n";
    out += "option.texture.format=" +
           std::string(texture_format_name(meta.options.texture.format)) + "\n";
    out += "option.texture.mips=" + std::to_string(meta.options.texture.mips) + "\n";
    out += "option.texture.normal_map=" +
           std::string(meta.options.texture.normal_map ? "1" : "0") + "\n";
    out += "option.texture.alpha_cutoff=" +
           std::to_string(static_cast<f64>(meta.options.texture.alpha_cutoff)) + "\n";
    out += "option.mesh.scale=" + std::to_string(static_cast<f64>(meta.options.mesh.scale)) + "\n";
    out += "option.mesh.up_axis=" +
           std::string(mesh_up_axis_name(meta.options.mesh.up_axis)) + "\n";
    out += "option.mesh.normals=" +
           std::string(meta.options.mesh.import_normals ? "1" : "0") + "\n";
    out += "option.mesh.tangents=" +
           std::string(meta.options.mesh.import_tangents ? "1" : "0") + "\n";
    out += "option.material.base_color=" +
           std::to_string(static_cast<f64>(meta.options.material.base_color.x)) + "," +
           std::to_string(static_cast<f64>(meta.options.material.base_color.y)) + "," +
           std::to_string(static_cast<f64>(meta.options.material.base_color.z)) + "," +
           std::to_string(static_cast<f64>(meta.options.material.base_color.w)) + "\n";
    out += "option.material.metallic=" +
           std::to_string(static_cast<f64>(meta.options.material.metallic)) + "\n";
    out += "option.material.roughness=" +
           std::to_string(static_cast<f64>(meta.options.material.roughness)) + "\n";
    out += "option.material.emissive=" +
           std::to_string(static_cast<f64>(meta.options.material.emissive_strength)) + "\n";
    out += "option.material.class=" +
           std::string(material_class_name(meta.options.material.material_class)) + "\n";
    out += "option.mesh.lod_bias=" +
           std::to_string(static_cast<f64>(meta.options.mesh.lod_bias)) + "\n";
    for (const AssetProduct& product : meta.products) {
        out += "product=" + percent_encode(product.path) + "|" + product.hash.hex() + "|" +
               std::to_string(product.size) + "\n";
    }
    for (const std::string& reference : meta.references) {
        out += "reference=" + percent_encode(reference) + "\n";
    }
    out += "cook_state=" + std::string(cook_state_name(meta.cook_state)) + "\n";
    out += "reimport_count=" + std::to_string(meta.reimport_count) + "\n";
    return out;
}

namespace {

// Shared parse body. It writes only into `meta`, which the gate wrapper chooses
// to be either the live object (legacy path) or a local staging object. This
// body, including every diagnostic and early return, is the original code.
bool parse_asset_meta_into(std::string_view text, AssetMeta& meta, std::string* error) {
    const usize newline = text.find('\n');
    const std::string_view header = text.substr(0, newline);
    constexpr std::string_view kPrefix = "whalemeta ";
    if (header.size() <= kPrefix.size() || header.substr(0, kPrefix.size()) != kPrefix) {
        set_error(error, "not an whalemeta sidecar");
        return false;
    }
    u32 version = 0;
    if (!parse_u32(header.substr(kPrefix.size()), version) || version == 0) {
        set_error(error, "invalid .whalemeta version");
        return false;
    }
    if (version > kAssetMetaVersion) {
        set_error(error, "unsupported .whalemeta version " + std::to_string(version) +
                             " (this editor supports " + std::to_string(kAssetMetaVersion) + ")");
        return false;
    }
    meta.version = static_cast<u16>(version);

    bool have_name = false;
    bool have_id = false;
    bool have_staged = false;
    usize position = newline == std::string_view::npos ? text.size() : newline + 1;
    while (position < text.size()) {
        const usize line_end = text.find('\n', position);
        std::string_view line = text.substr(
            position, line_end == std::string_view::npos ? text.size() - position : line_end - position);
        position = line_end == std::string_view::npos ? text.size() : line_end + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            continue;
        }
        const usize equals = line.find('=');
        if (equals == std::string_view::npos) {
            set_error(error, "malformed .whalemeta line");
            return false;
        }
        const std::string_view key = line.substr(0, equals);
        const std::string_view value = line.substr(equals + 1);

        if (key == "name") {
            if (!percent_decode(value, meta.name)) {
                set_error(error, "invalid .whalemeta name encoding");
                return false;
            }
            have_name = true;
        } else if (key == "id") {
            if (!asset::parse_asset_id(value, meta.id)) {
                set_error(error, "invalid .whalemeta asset id");
                return false;
            }
            have_id = true;
        } else if (key == "source") {
            if (!percent_decode(value, meta.source_path)) {
                set_error(error, "invalid .whalemeta source encoding");
                return false;
            }
        } else if (key == "staged") {
            if (!percent_decode(value, meta.staged_path)) {
                set_error(error, "invalid .whalemeta staged encoding");
                return false;
            }
            have_staged = true;
        } else if (key == "content_hash") {
            if (!parse_hash(value, meta.content_hash)) {
                set_error(error, "invalid .whalemeta content hash");
                return false;
            }
        } else if (key == "source_size") {
            if (!parse_u64(value, meta.source_size)) {
                set_error(error, "invalid .whalemeta source size");
                return false;
            }
        } else if (key == "importer") {
            if (!percent_decode(value, meta.importer)) {
                set_error(error, "invalid .whalemeta importer encoding");
                return false;
            }
        } else if (key == "importer_version") {
            if (!parse_u32(value, meta.importer_version)) {
                set_error(error, "invalid .whalemeta importer version");
                return false;
            }
        } else if (key == "options_hash") {
            if (!parse_hash(value, meta.options_hash)) {
                set_error(error, "invalid .whalemeta options hash");
                return false;
            }
        } else if (key == "option.texture.srgb") {
            if (!parse_bool(value, meta.options.texture.srgb)) {
                set_error(error, "invalid .whalemeta texture sRGB flag");
                return false;
            }
        } else if (key == "option.texture.format") {
            if (!parse_texture_format(value, meta.options.texture.format)) {
                set_error(error, "invalid .whalemeta texture format");
                return false;
            }
        } else if (key == "option.texture.mips") {
            if (!parse_u32(value, meta.options.texture.mips)) {
                set_error(error, "invalid .whalemeta texture mip count");
                return false;
            }
        } else if (key == "option.texture.normal_map") {
            if (!parse_bool(value, meta.options.texture.normal_map)) {
                set_error(error, "invalid .whalemeta normal map flag");
                return false;
            }
        } else if (key == "option.texture.alpha_cutoff") {
            if (!parse_f32(value, meta.options.texture.alpha_cutoff)) {
                set_error(error, "invalid .whalemeta alpha cutoff");
                return false;
            }
        } else if (key == "option.mesh.scale") {
            if (!parse_f32(value, meta.options.mesh.scale)) {
                set_error(error, "invalid .whalemeta mesh scale");
                return false;
            }
        } else if (key == "option.mesh.up_axis") {
            if (!parse_mesh_up_axis(value, meta.options.mesh.up_axis)) {
                set_error(error, "invalid .whalemeta up axis");
                return false;
            }
        } else if (key == "option.mesh.normals") {
            if (!parse_bool(value, meta.options.mesh.import_normals)) {
                set_error(error, "invalid .whalemeta normals flag");
                return false;
            }
        } else if (key == "option.mesh.tangents") {
            if (!parse_bool(value, meta.options.mesh.import_tangents)) {
                set_error(error, "invalid .whalemeta tangents flag");
                return false;
            }
        } else if (key == "option.material.base_color") {
            if (!parse_vec4(value, meta.options.material.base_color)) {
                set_error(error, "invalid .whalemeta base color");
                return false;
            }
        } else if (key == "option.material.metallic") {
            if (!parse_f32(value, meta.options.material.metallic)) {
                set_error(error, "invalid .whalemeta metallic value");
                return false;
            }
        } else if (key == "option.material.roughness") {
            if (!parse_f32(value, meta.options.material.roughness)) {
                set_error(error, "invalid .whalemeta roughness value");
                return false;
            }
        } else if (key == "option.material.emissive") {
            if (!parse_f32(value, meta.options.material.emissive_strength)) {
                set_error(error, "invalid .whalemeta emissive value");
                return false;
            }
        } else if (key == "option.material.class") {
            if (!parse_material_class(value, meta.options.material.material_class)) {
                set_error(error, "invalid .whalemeta material class");
                return false;
            }
        } else if (key == "option.mesh.lod_bias") {
            if (!parse_f32(value, meta.options.mesh.lod_bias)) {
                set_error(error, "invalid .whalemeta LOD bias");
                return false;
            }
        } else if (key == "product") {
            AssetProduct product;
            if (!parse_product(value, product)) {
                set_error(error, "invalid .whalemeta product record");
                return false;
            }
            meta.products.push_back(std::move(product));
        } else if (key == "reference") {
            std::string reference;
            if (!percent_decode(value, reference)) {
                set_error(error, "invalid .whalemeta reference encoding");
                return false;
            }
            meta.references.push_back(std::move(reference));
        } else if (key == "cook_state") {
            if (!parse_cook_state(value, meta.cook_state)) {
                set_error(error, "invalid .whalemeta cook state");
                return false;
            }
        } else if (key == "reimport_count") {
            if (!parse_u32(value, meta.reimport_count)) {
                set_error(error, "invalid .whalemeta reimport count");
                return false;
            }
        }
        // Unknown keys are ignored so a future minor addition still opens here.
    }

    if (!have_name || !have_id || !have_staged) {
        set_error(error, ".whalemeta is missing a required field");
        return false;
    }
    if (!meta.id.valid()) {
        set_error(error, ".whalemeta asset id is not valid");
        return false;
    }
    return true;
}

} // namespace

bool parse_asset_meta(std::string_view text, AssetMeta& meta, std::string* error) {
    if (!asset_meta_transactional_enabled()) {
        // Legacy path: clear first, then parse in place. Early returns therefore
        // still leave the same partial fields as before this opt-in feature.
        meta = AssetMeta{};
        return parse_asset_meta_into(text, meta, error);
    }
    // Transactional path: a local staging object absorbs every write. No
    // rejection reaches the caller's object; a success is one full commit.
    AssetMeta staged;
    if (!parse_asset_meta_into(text, staged, error)) {
        note_preserved_rejection();
        return false;
    }
    meta = std::move(staged);
    note_committed_load();
    return true;
}

bool load_asset_meta(const std::filesystem::path& path, AssetMeta& meta, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        note_file_rejection();
        set_error(error, "cannot open '" + path.string() + "'");
        return false;
    }
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!file.good() && !file.eof()) {
        note_file_rejection();
        set_error(error, "failed while reading '" + path.string() + "'");
        return false;
    }
    return parse_asset_meta(text, meta, error);
}

bool save_asset_meta(const std::filesystem::path& path, const AssetMeta& meta, std::string* error) {
    const std::string text = serialize_asset_meta(meta);
    return whale::core::write_file_atomic(
        path, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()), error);
}

std::filesystem::path asset_meta_path(const std::filesystem::path& staged_path) {
    std::filesystem::path path = staged_path;
    path += ".whalemeta";
    return path;
}

} // namespace whale::editor
