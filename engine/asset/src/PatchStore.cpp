#include "whale/asset/PatchStore.h"

#include "whale/asset/Hash.h"
#include "whale/asset/Pak.h"

#include "whale/core/AtomicFile.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <utility>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes,
                             std::string* error) {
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

[[nodiscard]] bool safe_relative_path(const std::filesystem::path& path) {
    if (path.empty() || path.is_absolute() || path.has_root_name() || path.has_root_directory()) {
        return false;
    }
    const std::string text = path.generic_string();
    if (text.find('\\') != std::string::npos || text.find(':') != std::string::npos) {
        return false;
    }
    for (const std::filesystem::path& part : path) {
        const std::string component = part.string();
        if (component.empty() || component == "." || component == "..") {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> fields;
    usize start = 0;
    while (true) {
        const usize separator = line.find('\t', start);
        if (separator == std::string::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, separator - start));
        start = separator + 1;
    }
    return fields;
}

[[nodiscard]] std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    usize start = 0;
    while (start < text.size()) {
        const usize end = text.find('\n', start);
        std::string line = end == std::string::npos ? text.substr(start) : text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return lines;
}

[[nodiscard]] std::string text_of(std::span<const u8> bytes) {
    if (bytes.empty()) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

} // namespace

bool valid_patch_version_id(std::string_view id) {
    if (id.empty() || id.size() > 64 || id == "." || id == "..") {
        return false;
    }
    for (const char character : id) {
        const bool alpha = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
        const bool digit = character >= '0' && character <= '9';
        if (!alpha && !digit && character != '.' && character != '_' && character != '-') {
            return false;
        }
    }
    return true;
}

std::vector<u8> encode_patch_version(const PatchVersion& version, std::string* error) {
    if (!valid_patch_version_id(version.id)) {
        set_error(error, "invalid patch version id \"" + version.id + "\"");
        return {};
    }
    if (version.layers.empty()) {
        set_error(error, "patch version has no layers");
        return {};
    }
    std::set<std::string> paths;
    std::string text = "WHALELAYERS\t1\n";
    text += "version\t" + version.id + "\n";
    for (usize index = 0; index < version.layers.size(); ++index) {
        const PatchLayerRef& layer = version.layers[index];
        if (!safe_relative_path(layer.pak)) {
            set_error(error, "invalid pak path in version descriptor");
            return {};
        }
        if (index == 0) {
            if (!layer.patch_manifest.empty()) {
                set_error(error, "the base layer cannot have a patch manifest");
                return {};
            }
        } else if (!safe_relative_path(layer.patch_manifest)) {
            set_error(error, "invalid patch manifest path in version descriptor");
            return {};
        }
        const std::string pak = layer.pak.generic_string();
        if (!paths.insert(pak).second) {
            set_error(error, "duplicate pak path in version descriptor: " + pak);
            return {};
        }
        text += "layer\t" + pak + "\t";
        text += layer.patch_manifest.empty() ? "-" : layer.patch_manifest.generic_string();
        text += "\n";
    }
    return std::vector<u8>(text.begin(), text.end());
}

bool parse_patch_version(std::span<const u8> bytes, PatchVersion& version, std::string* error) {
    version = PatchVersion{};
    const std::vector<std::string> lines = split_lines(text_of(bytes));
    if (lines.empty() || lines[0] != "WHALELAYERS\t1") {
        set_error(error, "patch version descriptor has a bad header");
        return false;
    }
    bool seen_version = false;
    std::set<std::string> paths;
    for (usize index = 1; index < lines.size(); ++index) {
        if (lines[index].empty()) {
            set_error(error, "patch version descriptor has an empty line");
            return false;
        }
        const std::vector<std::string> fields = split_tabs(lines[index]);
        if (fields.size() == 2 && fields[0] == "version") {
            if (seen_version || !valid_patch_version_id(fields[1])) {
                set_error(error, "patch version descriptor has an invalid version");
                return false;
            }
            version.id = fields[1];
            seen_version = true;
        } else if (fields.size() == 3 && fields[0] == "layer") {
            PatchLayerRef layer;
            layer.pak = std::filesystem::path(fields[1]);
            if (!safe_relative_path(layer.pak)) {
                set_error(error, "patch version descriptor has an unsafe pak path");
                return false;
            }
            if (!paths.insert(layer.pak.generic_string()).second) {
                set_error(error, "patch version descriptor has a duplicate pak path");
                return false;
            }
            if (fields[2] != "-") {
                layer.patch_manifest = std::filesystem::path(fields[2]);
                if (!safe_relative_path(layer.patch_manifest)) {
                    set_error(error, "patch version descriptor has an unsafe manifest path");
                    return false;
                }
            }
            version.layers.push_back(std::move(layer));
        } else {
            set_error(error, "patch version descriptor has an unknown line");
            return false;
        }
    }
    if (!seen_version || version.layers.empty()) {
        set_error(error, "patch version descriptor is incomplete");
        return false;
    }
    if (!version.layers.front().patch_manifest.empty()) {
        set_error(error, "the base layer cannot have a patch manifest");
        return false;
    }
    for (usize index = 1; index < version.layers.size(); ++index) {
        if (version.layers[index].patch_manifest.empty()) {
            set_error(error, "patch layer is missing its manifest");
            return false;
        }
    }
    return true;
}

PatchStore::PatchStore(std::filesystem::path root) : root_(std::move(root)) {}

std::filesystem::path PatchStore::version_directory(std::string_view id) const {
    return root_ / kPatchVersionsDir / std::filesystem::path(std::string(id));
}

bool PatchStore::read_version(std::string_view id, PatchVersion& version, std::string* error) const {
    if (!valid_patch_version_id(id)) {
        set_error(error, "invalid patch version id");
        return false;
    }
    std::vector<u8> bytes;
    if (!read_file(version_directory(id) / kPatchVersionFile, bytes, error)) {
        return false;
    }
    if (!parse_patch_version(bytes, version, error)) {
        return false;
    }
    if (version.id != id) {
        set_error(error, "patch version descriptor does not match its directory");
        return false;
    }
    return true;
}

bool PatchStore::validate_version(const PatchVersion& version, std::string* error) const {
    const std::vector<u8> descriptor = encode_patch_version(version, error);
    if (descriptor.empty()) {
        return false;
    }
    const std::filesystem::path directory = version_directory(version.id);

    std::vector<PatchManifest> chain;
    chain.reserve(version.layers.size() - 1);
    u64 base_build_id = 0;
    for (usize index = 0; index < version.layers.size(); ++index) {
        const PatchLayerRef& layer = version.layers[index];
        const std::filesystem::path pak_path = directory / layer.pak;
        std::vector<u8> pak_bytes;
        if (!read_file(pak_path, pak_bytes, error)) {
            return false;
        }
        PakOpenOptions options;
        options.strict_string_table = true;
        PakReader reader;
        if (!reader.open(std::span<const u8>(pak_bytes), options, error)) {
            return false;
        }
        if (index == 0) {
            base_build_id = reader.build_id();
            continue;
        }
        std::vector<u8> manifest_bytes;
        if (!read_file(directory / layer.patch_manifest, manifest_bytes, error)) {
            return false;
        }
        PatchManifest manifest;
        if (!parse_patch_manifest(manifest_bytes, manifest, error)) {
            return false;
        }
        if (manifest.pak_build_id != reader.build_id()) {
            set_error(error, "patch manifest does not describe its patch pak");
            return false;
        }
        if (hash128(pak_bytes) != manifest.pak_digest) {
            set_error(error, "patch pak digest does not match its manifest");
            return false;
        }
        for (const PatchChange& change : manifest.changes) {
            const PakEntry* entry = reader.find(change.path);
            if (entry == nullptr || entry->id != change.id || entry->kind != change.kind ||
                entry->sub != change.sub || entry->raw_size != change.raw_size ||
                entry->hash != change.product_hash) {
                set_error(error, "patch manifest change does not match its pak entry: " + change.path);
                return false;
            }
            if ((entry->codec == PakCodec::ZstdDelta) != change.delta) {
                set_error(error, "patch manifest delta flag does not match its pak entry: " + change.path);
                return false;
            }
        }
        for (const PakEntry& entry : reader.entries()) {
            if (find_patch_change(manifest, entry.path) == nullptr) {
                set_error(error, "patch pak entry is not listed in its manifest: " + entry.path);
                return false;
            }
        }
        chain.push_back(std::move(manifest));
    }
    if (!validate_patch_chain(chain, base_build_id, error)) {
        return false;
    }

    // Build the merged view once so tombstone conflicts are caught before the
    // version can be activated.
    LayeredPak layered;
    for (usize index = 0; index < version.layers.size(); ++index) {
        std::vector<std::string> removals;
        if (index > 0) {
            for (const PatchRemoval& removal : chain[index - 1].removals) {
                if (layered.find(removal.path) == nullptr) {
                    set_error(error, "patch removes a path that is not present: " + removal.path);
                    return false;
                }
                removals.push_back(removal.path);
            }
        }
        if (!layered.add_layer(directory / version.layers[index].pak, removals, error)) {
            return false;
        }
    }
    return true;
}

bool PatchStore::add_version(const PatchVersion& version, std::string* error) {
    std::error_code code;
    const std::filesystem::path directory = version_directory(version.id);
    if (!std::filesystem::is_directory(directory, code)) {
        set_error(error, "version directory does not exist: " + directory.string());
        return false;
    }
    if (!validate_version(version, error)) {
        return false;
    }
    const std::vector<u8> descriptor = encode_patch_version(version, error);
    if (descriptor.empty()) {
        return false;
    }
    return whale::core::write_file_atomic(directory / kPatchVersionFile, descriptor, error);
}

bool PatchStore::read_state(std::string& active, std::string& previous, std::string* error) const {
    active.clear();
    previous.clear();
    const std::filesystem::path path = root_ / kPatchStateDir / kPatchStateFile;
    std::error_code code;
    if (!std::filesystem::exists(path, code)) {
        return true;
    }
    std::vector<u8> bytes;
    if (!read_file(path, bytes, error)) {
        return false;
    }
    const std::vector<std::string> lines = split_lines(text_of(bytes));
    if (lines.size() != 3 || lines[0] != "WHALESTATE\t1") {
        set_error(error, "active state file is invalid");
        return false;
    }
    bool seen_active = false;
    bool seen_previous = false;
    for (usize index = 1; index < lines.size(); ++index) {
        const std::vector<std::string> fields = split_tabs(lines[index]);
        if (fields.size() != 2) {
            set_error(error, "active state file has an invalid line");
            return false;
        }
        if (fields[0] == "active" && !seen_active) {
            if (!fields[1].empty() && !valid_patch_version_id(fields[1])) {
                set_error(error, "active state has an invalid version id");
                return false;
            }
            active = fields[1];
            seen_active = true;
        } else if (fields[0] == "previous" && !seen_previous) {
            if (!fields[1].empty() && !valid_patch_version_id(fields[1])) {
                set_error(error, "active state has an invalid previous version id");
                return false;
            }
            previous = fields[1];
            seen_previous = true;
        } else {
            set_error(error, "active state file has an unknown line");
            return false;
        }
    }
    if (!seen_active || !seen_previous) {
        set_error(error, "active state file is incomplete");
        return false;
    }
    return true;
}

bool PatchStore::write_state(std::string_view active, std::string_view previous,
                             std::string* error) const {
    if (!active.empty() && !valid_patch_version_id(active)) {
        set_error(error, "invalid active version id");
        return false;
    }
    if (!previous.empty() && !valid_patch_version_id(previous)) {
        set_error(error, "invalid previous version id");
        return false;
    }
    std::string text = "WHALESTATE\t1\n";
    text += "active\t";
    text += active;
    text += "\nprevious\t";
    text += previous;
    text += "\n";
    const std::vector<u8> bytes(text.begin(), text.end());
    return whale::core::write_file_atomic(root_ / kPatchStateDir / kPatchStateFile, bytes, error);
}

bool PatchStore::activate(std::string_view id, std::string* error) {
    PatchVersion version;
    if (!read_version(id, version, error)) {
        return false;
    }
    if (!validate_version(version, error)) {
        return false;
    }
    std::string active;
    std::string previous;
    if (!read_state(active, previous, error)) {
        return false;
    }
    if (active == id) {
        return true;
    }
    return write_state(id, active, error);
}

bool PatchStore::install(const PatchVersion& version, std::string* error) {
    if (!add_version(version, error)) {
        return false;
    }
    return activate(version.id, error);
}

bool PatchStore::rollback(std::string* error) {
    std::string active;
    std::string previous;
    if (!read_state(active, previous, error)) {
        return false;
    }
    if (previous.empty()) {
        set_error(error, "there is no previous version to roll back to");
        return false;
    }
    PatchVersion version;
    if (!read_version(previous, version, error)) {
        return false;
    }
    if (!validate_version(version, error)) {
        return false;
    }
    return write_state(previous, active, error);
}

std::string PatchStore::active_version() const {
    std::string active;
    std::string previous;
    if (!read_state(active, previous, nullptr)) {
        return {};
    }
    return active;
}

std::string PatchStore::previous_version() const {
    std::string active;
    std::string previous;
    if (!read_state(active, previous, nullptr)) {
        return {};
    }
    return previous;
}

bool PatchStore::open_version(std::string_view id, LayeredPak& layered, std::string* error) const {
    // The layered archive is an output parameter, not an accumulator: opening a
    // version twice used to merge two layer stacks into one archive.
    if (layered.layer_count() != 0) {
        set_error(error, "patch store requires an empty layered archive");
        return false;
    }
    PatchVersion version;
    if (!read_version(id, version, error)) {
        return false;
    }
    if (!validate_version(version, error)) {
        return false;
    }
    const std::filesystem::path directory = version_directory(id);
    std::vector<PatchManifest> chain;
    chain.reserve(version.layers.size() - 1);
    for (usize index = 1; index < version.layers.size(); ++index) {
        std::vector<u8> bytes;
        if (!read_file(directory / version.layers[index].patch_manifest, bytes, error)) {
            return false;
        }
        PatchManifest manifest;
        if (!parse_patch_manifest(bytes, manifest, error)) {
            return false;
        }
        chain.push_back(std::move(manifest));
    }
    // Assemble into a scratch archive so a failure part-way through the layer
    // chain leaves the caller's archive untouched.
    LayeredPak staged;
    for (usize index = 0; index < version.layers.size(); ++index) {
        std::vector<std::string> removals;
        if (index > 0) {
            for (const PatchRemoval& removal : chain[index - 1].removals) {
                removals.push_back(removal.path);
            }
        }
        if (!staged.add_layer(directory / version.layers[index].pak, removals, error)) {
            return false;
        }
    }
    layered = std::move(staged);
    return true;
}

bool PatchStore::open_active(LayeredPak& layered, std::string* error) const {
    const std::string active = active_version();
    if (active.empty()) {
        set_error(error, "no active patch version");
        return false;
    }
    return open_version(active, layered, error);
}

} // namespace whale::asset
