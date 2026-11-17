#pragma once

// Internal helpers shared by the Keystone translation units. Never installed;
// not part of the public API.

#include "whale/keystone/Keystone.h"

#include <algorithm>
#include <cmath>

namespace whale::keystone::detail {

// Tags are kept sorted and unique so merging, containment and equality are
// plain ordered-array operations. Array has no iterator insert, so insert is
// push plus a sort and an in-place dedupe.
inline void tags_insert(TagSet& tags, const std::string& tag) {
    tags.push_back(tag);
    std::sort(tags.begin(), tags.end());
    usize unique = 1;
    for (usize index = 1; index < tags.size(); ++index) {
        if (tags[index] != tags[unique - 1]) {
            tags[unique++] = tags[index];
        }
    }
    while (tags.size() > unique) {
        tags.pop_back();
    }
}

inline void tags_erase(TagSet& tags, const std::string& tag) {
    for (usize index = 0; index < tags.size(); ++index) {
        if (tags[index] == tag) {
            for (usize shift = index + 1; shift < tags.size(); ++shift) {
                tags[shift - 1] = tags[shift];
            }
            tags.pop_back();
            return;
        }
    }
}

[[nodiscard]] inline bool tags_contains(const TagSet& tags, const std::string& tag) {
    for (const std::string& entry : tags) {
        if (entry == tag) {
            return true;
        }
    }
    return false;
}

// An empty query is permissive: it matches everything.
[[nodiscard]] inline bool query_matches(const TagQuery& query, const TagSet& tags) {
    if (query.is_empty()) {
        return true;
    }
    for (const std::string& required : query.require_all) {
        if (!tags_contains(tags, required)) {
            return false;
        }
    }
    for (const std::string& excluded : query.exclude_any) {
        if (tags_contains(tags, excluded)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline TagSet merged_tags(const TagSet& left, const TagSet& right) {
    TagSet merged = left;
    for (const std::string& tag : right) {
        tags_insert(merged, tag);
    }
    return merged;
}

// Any-of overlap between the slot's behavior keys and the request's keys. An
// empty request list does not filter.
[[nodiscard]] inline bool behavior_keys_overlap(const Array<std::string>& slot_keys,
                                                const Array<std::string>& request_keys) {
    if (request_keys.empty()) {
        return true;
    }
    for (const std::string& key : slot_keys) {
        for (const std::string& requested : request_keys) {
            if (key == requested) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] inline bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace whale::keystone::detail
