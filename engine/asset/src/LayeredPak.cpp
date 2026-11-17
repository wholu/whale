#include "whale/asset/LayeredPak.h"

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] auto identity_key(const PakEntry& entry) {
    return std::make_tuple(entry.id.hi, entry.id.lo, static_cast<u32>(entry.kind), entry.sub);
}

} // namespace

bool LayeredPak::add_layer(const std::filesystem::path& path, std::span<const std::string> removals,
                           std::string* error) {
    PakOpenOptions options;
    options.strict_string_table = true;
    Layer layer;
    if (!layer.reader.open(path, options, error)) {
        return false;
    }
    return append_layer(std::move(layer), removals, error);
}

bool LayeredPak::add_layer(std::span<const u8> bytes, std::span<const std::string> removals,
                           std::string* error) {
    PakOpenOptions options;
    options.strict_string_table = true;
    Layer layer;
    if (!layer.reader.open(bytes, options, error)) {
        return false;
    }
    return append_layer(std::move(layer), removals, error);
}

bool LayeredPak::append_layer(Layer layer, std::span<const std::string> removals,
                              std::string* error) {
    // Normalize and check the whole tombstone list first. A bad removal must
    // reject the layer before any merged state changes, otherwise the caller
    // sees a failed add_layer() while find()/read() already expose the new
    // entries.
    std::vector<std::string> normalized_removals;
    normalized_removals.reserve(removals.size());
    for (const std::string& removal : removals) {
        const std::string normalized = normalize_pak_path(removal);
        if (normalized.empty()) {
            set_error(error, "invalid removal path \"" + removal + "\"");
            return false;
        }
        if (layer.reader.find(normalized) != nullptr) {
            set_error(error, "layer both provides and removes \"" + normalized + "\"");
            return false;
        }
        normalized_removals.push_back(normalized);
    }

    layers_.push_back(std::move(layer));
    const usize index = layers_.size() - 1;
    Layer& added = layers_.back();
    for (usize entry_index = 0; entry_index < added.reader.size(); ++entry_index) {
        const PakEntry& entry = added.reader.entries()[entry_index];
        // A layer may move an identity to a new path. Keep the path and id
        // views consistent by dropping the old path before the id is re-bound;
        // otherwise find(old_path) keeps returning the stale entry while
        // find(id) returns the new one.
        if (const auto existing = by_id_.find(identity_key(entry)); existing != by_id_.end()) {
            const Merged& previous = existing->second;
            const PakEntry& previous_entry =
                layers_[previous.layer].reader.entries()[previous.index];
            if (previous_entry.path != entry.path) {
                by_path_.erase(previous_entry.path);
            }
        }
        erase_path_from_id_map(entry.path);
        by_path_[entry.path] = Merged{index, entry_index};
        by_id_[identity_key(entry)] = Merged{index, entry_index};
        removed_.erase(entry.path);
    }
    for (const std::string& normalized : normalized_removals) {
        erase_path_from_id_map(normalized);
        by_path_.erase(normalized);
        removed_.insert(normalized);
        added.removals.insert(normalized);
    }
    return true;
}

void LayeredPak::erase_path_from_id_map(const std::string& path) {
    const auto found = by_path_.find(path);
    if (found == by_path_.end()) {
        return;
    }
    const Merged& previous = found->second;
    const PakEntry& entry = layers_[previous.layer].reader.entries()[previous.index];
    by_id_.erase(identity_key(entry));
}

const PakEntry* LayeredPak::find(std::string_view path) const {
    const std::string normalized = normalize_pak_path(path);
    if (normalized.empty()) {
        return nullptr;
    }
    const auto found = by_path_.find(normalized);
    if (found == by_path_.end()) {
        return nullptr;
    }
    return &layers_[found->second.layer].reader.entries()[found->second.index];
}

const PakEntry* LayeredPak::find(const AssetId& id, ProductKind kind, u32 sub) const {
    if (!id.valid()) {
        return nullptr;
    }
    const auto found = by_id_.find(std::make_tuple(id.hi, id.lo, static_cast<u32>(kind), sub));
    if (found == by_id_.end()) {
        return nullptr;
    }
    return &layers_[found->second.layer].reader.entries()[found->second.index];
}

LayeredPak::BaseEntry LayeredPak::find_base(usize layer, std::string_view path) const {
    for (usize index = layer; index-- > 0;) {
        if (const PakEntry* entry = layers_[index].reader.find(path); entry != nullptr) {
            return BaseEntry{index, entry};
        }
        if (layers_[index].removals.contains(std::string(path))) {
            return {};
        }
    }
    return {};
}

bool LayeredPak::read_entry(usize layer, const PakEntry& entry, std::vector<u8>& bytes,
                            std::string* error) const {
    if (entry.codec != PakCodec::ZstdDelta) {
        return layers_[layer].reader.read(entry, bytes, error);
    }
    const BaseEntry base = find_base(layer, entry.path);
    if (base.entry == nullptr) {
        set_error(error, "delta pak entry \"" + entry.path + "\" has no base in a lower layer");
        return false;
    }
    std::vector<u8> base_bytes;
    if (!read_entry(base.layer, *base.entry, base_bytes, error)) {
        return false;
    }
    return layers_[layer].reader.read_with_base(entry, base_bytes, bytes, error);
}

bool LayeredPak::read(std::string_view path, std::vector<u8>& bytes, std::string* error) const {
    const std::string normalized = normalize_pak_path(path);
    const auto found = by_path_.find(normalized);
    if (found == by_path_.end()) {
        set_error(error, "pak entry not found in any layer: " + std::string(path));
        return false;
    }
    const PakEntry& entry = layers_[found->second.layer].reader.entries()[found->second.index];
    return read_entry(found->second.layer, entry, bytes, error);
}

bool LayeredPak::read_id(const AssetId& id, ProductKind kind, u32 sub, std::vector<u8>& bytes,
                         std::string* error) const {
    const auto found = by_id_.find(std::make_tuple(id.hi, id.lo, static_cast<u32>(kind), sub));
    if (found == by_id_.end()) {
        set_error(error, "pak product not found in any layer: " + asset_id_to_string(id));
        return false;
    }
    const PakEntry& entry = layers_[found->second.layer].reader.entries()[found->second.index];
    return read_entry(found->second.layer, entry, bytes, error);
}

bool LayeredPak::verify(std::string* error) const {
    std::vector<u8> bytes;
    for (usize layer_index = 0; layer_index < layers_.size(); ++layer_index) {
        for (const PakEntry& entry : layers_[layer_index].reader.entries()) {
            if (!read_entry(layer_index, entry, bytes, error)) {
                return false;
            }
        }
    }
    return true;
}

bool LayeredPak::removed(std::string_view path) const {
    const std::string normalized = normalize_pak_path(path);
    return !normalized.empty() && removed_.contains(normalized);
}

std::vector<std::string> LayeredPak::paths() const {
    std::vector<std::string> result;
    result.reserve(by_path_.size());
    for (const auto& [path, merged] : by_path_) {
        static_cast<void>(merged);
        result.push_back(path);
    }
    return result;
}

u64 LayeredPak::layer_build_id(usize layer) const {
    return layer < layers_.size() ? layers_[layer].reader.build_id() : 0;
}

} // namespace whale::asset
