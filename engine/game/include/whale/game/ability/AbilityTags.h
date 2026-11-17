#pragma once

#include "whale/core/Config.h"

#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whale::game::ability {

// Hierarchical gameplay tags, authored as dotted names ("Ability.Fire.Fireball").
// A tag id is assigned in registration order and is only meaningful inside the
// registry that produced it. Ids stay stable for the lifetime of the registry;
// registering new tags never renumbers existing ones.
using TagId = u32;
inline constexpr TagId kInvalidTag = 0;

class TagRegistry {
public:
    // Registers the tag and any missing ancestors. Returns kInvalidTag for an
    // empty name or "None". Re-registering a name returns the original id.
    TagId register_tag(std::string_view name);
    [[nodiscard]] TagId find_tag(std::string_view name) const;
    [[nodiscard]] bool is_valid(TagId tag) const {
        return tag != kInvalidTag && static_cast<usize>(tag) <= entries_.size();
    }

    // References remain valid while tags are registered (deque storage).
    [[nodiscard]] const std::string& name(TagId tag) const;
    [[nodiscard]] TagId parent(TagId tag) const;
    [[nodiscard]] usize size() const noexcept { return entries_.size(); }

    // True when `tag` equals `query` or descends from it. Parents do not match
    // child queries: owning "Status" does not satisfy "Status.Burning".
    [[nodiscard]] bool matches(TagId tag, TagId query) const;

    void clear();

private:
    struct Entry {
        std::string name;
        TagId parent = kInvalidTag;
    };

    TagId intern(std::string_view name);

    std::deque<Entry> entries_;
    std::unordered_map<std::string, TagId> lookup_;
};

// A ref-counted set of owned tags. Counts matter because an ability and an
// effect may both grant the same tag; removing one must not clear the other.
// Iteration order is ascending tag id so state hashes and tests are stable.
class TagContainer {
public:
    void add(TagId tag);
    // Returns true when the tag count reached zero and the entry was erased.
    bool remove(TagId tag);
    void remove_count(TagId tag, u32 count);
    void clear();

    [[nodiscard]] bool has(TagId query, const TagRegistry& registry) const;
    [[nodiscard]] bool has_exact(TagId tag) const;
    [[nodiscard]] bool has_any(const TagContainer& other, const TagRegistry& registry) const;
    [[nodiscard]] bool has_all(const TagContainer& other, const TagRegistry& registry) const;
    [[nodiscard]] u32 count(TagId tag) const;
    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
    [[nodiscard]] usize size() const noexcept { return entries_.size(); }

    [[nodiscard]] const std::vector<std::pair<TagId, u32>>& entries() const noexcept { return entries_; }
    [[nodiscard]] u64 hash() const;

private:
    // Sorted by tag id.
    std::vector<std::pair<TagId, u32>> entries_;
};

} // namespace whale::game::ability
