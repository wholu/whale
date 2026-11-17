#include "whale/game/ability/AbilityTags.h"

#include <algorithm>

namespace whale::game::ability {
namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

u64 mix(u64 hash, u64 value) {
    hash ^= value;
    hash *= kFnvPrime;
    return hash;
}

} // namespace

TagId TagRegistry::register_tag(std::string_view name) {
    if (name.empty() || name == "None") {
        return kInvalidTag;
    }
    if (const auto it = lookup_.find(std::string(name)); it != lookup_.end()) {
        return it->second;
    }
    return intern(name);
}

TagId TagRegistry::intern(std::string_view name) {
    // Ancestors are interned recursively, and an ancestor may already exist
    // when a new child is registered; reuse it instead of duplicating ids.
    if (const auto it = lookup_.find(std::string(name)); it != lookup_.end()) {
        return it->second;
    }

    // Ancestors first so a child's parent always has a smaller id.
    const usize dot = name.rfind('.');
    TagId parent = kInvalidTag;
    if (dot != std::string_view::npos && dot > 0) {
        parent = intern(name.substr(0, dot));
    }

    entries_.push_back(Entry{std::string(name), parent});
    const TagId id = static_cast<TagId>(entries_.size());
    lookup_.emplace(entries_.back().name, id);
    return id;
}

TagId TagRegistry::find_tag(std::string_view name) const {
    const auto it = lookup_.find(std::string(name));
    return it == lookup_.end() ? kInvalidTag : it->second;
}

const std::string& TagRegistry::name(TagId tag) const {
    static const std::string kEmpty;
    if (!is_valid(tag)) {
        return kEmpty;
    }
    return entries_[tag - 1].name;
}

TagId TagRegistry::parent(TagId tag) const {
    if (!is_valid(tag)) {
        return kInvalidTag;
    }
    return entries_[tag - 1].parent;
}

bool TagRegistry::matches(TagId tag, TagId query) const {
    if (query == kInvalidTag) {
        // Querying an unset tag never matches, mirroring "empty means no
        // requirement"; callers that want "unrestricted" skip the query.
        return false;
    }
    TagId current = tag;
    while (current != kInvalidTag) {
        if (current == query) {
            return true;
        }
        current = parent(current);
    }
    return false;
}

void TagRegistry::clear() {
    entries_.clear();
    lookup_.clear();
}

void TagContainer::add(TagId tag) {
    if (tag == kInvalidTag) {
        return;
    }
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), tag,
                                     [](const auto& entry, TagId value) { return entry.first < value; });
    if (it != entries_.end() && it->first == tag) {
        ++it->second;
        return;
    }
    entries_.insert(it, std::pair<TagId, u32>{tag, 1u});
}

bool TagContainer::remove(TagId tag) {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), tag,
                                     [](const auto& entry, TagId value) { return entry.first < value; });
    if (it == entries_.end() || it->first != tag) {
        return false;
    }
    if (it->second > 1) {
        --it->second;
        return false;
    }
    entries_.erase(it);
    return true;
}

void TagContainer::remove_count(TagId tag, u32 count) {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), tag,
                                     [](const auto& entry, TagId value) { return entry.first < value; });
    if (it == entries_.end() || it->first != tag) {
        return;
    }
    if (count >= it->second) {
        entries_.erase(it);
        return;
    }
    it->second -= count;
}

void TagContainer::clear() {
    entries_.clear();
}

bool TagContainer::has(TagId query, const TagRegistry& registry) const {
    if (query == kInvalidTag) {
        return false;
    }
    return std::any_of(entries_.begin(), entries_.end(),
                       [&](const auto& entry) { return registry.matches(entry.first, query); });
}

bool TagContainer::has_exact(TagId tag) const {
    return count(tag) > 0;
}

bool TagContainer::has_any(const TagContainer& other, const TagRegistry& registry) const {
    return std::any_of(other.entries_.begin(), other.entries_.end(),
                       [&](const auto& entry) { return has(entry.first, registry); });
}

bool TagContainer::has_all(const TagContainer& other, const TagRegistry& registry) const {
    return std::all_of(other.entries_.begin(), other.entries_.end(),
                       [&](const auto& entry) { return has(entry.first, registry); });
}

u32 TagContainer::count(TagId tag) const {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), tag,
                                     [](const auto& entry, TagId value) { return entry.first < value; });
    if (it == entries_.end() || it->first != tag) {
        return 0;
    }
    return it->second;
}

u64 TagContainer::hash() const {
    u64 value = kFnvOffset;
    value = mix(value, entries_.size());
    for (const auto& [tag, count] : entries_) {
        value = mix(value, tag);
        value = mix(value, count);
    }
    return value;
}

} // namespace whale::game::ability
