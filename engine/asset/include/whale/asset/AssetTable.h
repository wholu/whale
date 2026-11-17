#pragma once

// Typed asset table (architecture step 4c).
//
// The registry resolves *bytes*; a renderer needs *objects*. `AssetTable<T>` is the one place that mapping
// lives: it hands out a pointer for an `AssetId`, remembers a revision per entry so an uploader can tell
// "the same asset, unchanged" from "the same id, rebuilt", and owns nothing. The collection that created the
// assets keeps owning them, which is what stops a table from outliving its entries silently.
//
// Why a revision instead of just a pointer: a hot reload replaces the payload under the same identity. A GPU
// upload keyed on the pointer would keep a stale copy whenever the allocator handed the same address back;
// keyed on (id, revision) it cannot.

#include "Asset.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <unordered_map>
#include <vector>

namespace whale::asset {

// `AssetId` is a plain 128-bit key with no hash of its own, so the table supplies one instead of growing the
// key type (which other code compares, not hashes). Mixing both halves keeps ids that differ only in `lo`
// from colliding.
struct AssetIdHash {
    [[nodiscard]] std::size_t operator()(const AssetId& id) const noexcept {
        u64 mixed = id.hi * 0x9E3779B97F4A7C15ull ^ (id.lo + 0x165667B19E3779F9ull);
        mixed ^= mixed >> 29;
        mixed *= 0xBF58476D1CE4E5B9ull;
        mixed ^= mixed >> 32;
        return static_cast<std::size_t>(mixed);
    }
};

template <typename T>
class AssetTable {
public:
    struct Entry {
        T* asset = nullptr;
        // Bumped by every `set()` for that id, including a re-set with the same pointer.
        u32 revision = 0;
    };

    // Registers or replaces an entry. Returns the new revision. A null asset removes the entry instead, so a
    // dangling pointer can never be handed out after an unload.
    u32 set(const AssetId& id, T* asset) {
        if (asset == nullptr) {
            entries_.erase(id);
            return 0;
        }
        Entry& entry = entries_[id];
        entry.asset = asset;
        return ++entry.revision;
    }

    [[nodiscard]] T* find(const AssetId& id) const {
        const auto it = entries_.find(id);
        return it == entries_.end() ? nullptr : it->second.asset;
    }

    // Zero when absent, so a caller can compare against a remembered revision without special-casing.
    [[nodiscard]] u32 revision(const AssetId& id) const {
        const auto it = entries_.find(id);
        return it == entries_.end() ? 0u : it->second.revision;
    }

    [[nodiscard]] bool contains(const AssetId& id) const { return entries_.find(id) != entries_.end(); }
    [[nodiscard]] std::size_t size() const { return entries_.size(); }
    [[nodiscard]] bool empty() const { return entries_.empty(); }

    void erase(const AssetId& id) { entries_.erase(id); }
    void clear() { entries_.clear(); }

    // Snapshot of every id whose asset is usable, ordered by id so a cooking pass or a log is reproducible.
    [[nodiscard]] std::vector<AssetId> usable_ids() const {
        std::vector<AssetId> ids;
        ids.reserve(entries_.size());
        for (const auto& [id, entry] : entries_) {
            if (entry.asset != nullptr && entry.asset->usable()) {
                ids.push_back(id);
            }
        }
        std::sort(ids.begin(), ids.end(), [](const AssetId& a, const AssetId& b) {
            return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo;
        });
        return ids;
    }

    // Total bytes of the usable entries, for a budget line next to the table's size.
    [[nodiscard]] u64 measured_bytes() const {
        u64 total = 0;
        for (const auto& [id, entry] : entries_) {
            (void)id;
            if (entry.asset != nullptr && entry.asset->usable()) {
                total += entry.asset->byte_size();
            }
        }
        return total;
    }

private:
    std::unordered_map<AssetId, Entry, AssetIdHash> entries_;
};

} // namespace whale::asset
