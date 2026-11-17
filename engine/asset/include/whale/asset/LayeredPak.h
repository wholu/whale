#pragma once

#include "whale/asset/Pak.h"

#include <filesystem>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace whale::asset {

// A base pak plus an ordered chain of patch paks.
//
// Layer 0 is the base. Every later layer overrides entries by path and by
// (AssetId, kind, sub), and may carry a tombstone list so a patch can remove a
// product. Delta entries (codec 2) are resolved against the nearest entry with
// the same path in a lower layer; a tombstone between the delta and its base
// makes the delta unreadable, which the reader reports instead of guessing.
//
// Layer order is the application order, not a priority score: the last layer
// that mentions a path wins. This mirrors the pck/PCK patch model where a
// patch's delta records chain onto the currently installed file.
class LayeredPak {
public:
    [[nodiscard]] bool add_layer(const std::filesystem::path& path,
                                 std::span<const std::string> removals = {},
                                 std::string* error = nullptr);
    [[nodiscard]] bool add_layer(std::span<const u8> bytes,
                                 std::span<const std::string> removals = {},
                                 std::string* error = nullptr);

    [[nodiscard]] const PakEntry* find(std::string_view path) const;
    [[nodiscard]] const PakEntry* find(const AssetId& id, ProductKind kind = ProductKind::Mesh,
                                       u32 sub = 0) const;

    [[nodiscard]] bool read(std::string_view path, std::vector<u8>& bytes,
                            std::string* error = nullptr) const;
    [[nodiscard]] bool read_id(const AssetId& id, ProductKind kind, u32 sub, std::vector<u8>& bytes,
                               std::string* error = nullptr) const;

    // Verifies every entry in every layer, resolving delta entries through the
    // layers below them.
    [[nodiscard]] bool verify(std::string* error = nullptr) const;

    [[nodiscard]] bool removed(std::string_view path) const;
    [[nodiscard]] std::vector<std::string> paths() const;
    [[nodiscard]] usize layer_count() const noexcept { return layers_.size(); }
    [[nodiscard]] u64 layer_build_id(usize layer) const;
    [[nodiscard]] const PakReader& layer(usize layer) const { return layers_[layer].reader; }
    [[nodiscard]] usize entry_count() const noexcept { return by_path_.size(); }

private:
    struct Layer {
        PakReader reader;
        std::set<std::string> removals;
    };
    struct Merged {
        usize layer = 0;
        usize index = 0;
    };
    struct BaseEntry {
        usize layer = 0;
        const PakEntry* entry = nullptr;
    };

    [[nodiscard]] bool read_entry(usize layer, const PakEntry& entry, std::vector<u8>& bytes,
                                  std::string* error) const;
    [[nodiscard]] BaseEntry find_base(usize layer, std::string_view path) const;
    void erase_path_from_id_map(const std::string& path);
    // Validates the tombstone list before touching any merged state, so a
    // rejected layer cannot leave the archive half-applied.
    [[nodiscard]] bool append_layer(Layer layer, std::span<const std::string> removals,
                                    std::string* error);

    std::vector<Layer> layers_;
    std::map<std::string, Merged> by_path_;
    std::map<std::tuple<u64, u64, u32, u32>, Merged> by_id_;
    std::set<std::string> removed_;
};

} // namespace whale::asset
