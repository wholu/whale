#include "whale/material/MaterialCache.h"

#include <limits>

namespace whale::material {

MaterialCache::MaterialCache(usize capacity) : capacity_(capacity) {}

bool MaterialCache::contains(u64 artifact_key) const {
    return entries_.find(artifact_key) != entries_.end();
}

void MaterialCache::clear() {
    entries_.clear();
}

void MaterialCache::evict_if_needed() {
    while (entries_.size() > capacity_) {
        u64 oldest_key = 0;
        u64 oldest_tick = std::numeric_limits<u64>::max();
        for (const auto& [key, entry] : entries_) {
            if (entry.last_used < oldest_tick) {
                oldest_tick = entry.last_used;
                oldest_key = key;
            }
        }
        entries_.erase(oldest_key);
        ++stats_.evictions;
    }
}

MaterialCompileResult MaterialCache::compile(const MaterialGraph& graph,
                                             const MaterialCompileOptions& options) {
    const u64 key = material_artifact_key(graph, options);
    const auto existing = entries_.find(key);
    if (existing != entries_.end()) {
        ++stats_.hits;
        existing->second.last_used = ++clock_;
        MaterialCompileResult result;
        result.success = true;
        result.plan = existing->second.plan;
        result.graph_hash = result.plan.graph_hash;
        result.source_hash = result.plan.source_hash;
        result.artifact_key = result.plan.artifact_key;
        result.permutation = result.plan.permutation;
        return result;
    }

    ++stats_.misses;
    MaterialCompileResult result = compile_material(graph, options);
    if (!result.success) {
        return result;
    }
    ++stats_.compiles;
    if (capacity_ != 0) {
        Entry entry;
        entry.plan = result.plan;
        entry.last_used = ++clock_;
        entries_.insert_or_assign(result.artifact_key, std::move(entry));
        evict_if_needed();
    }
    return result;
}

bool MaterialCache::compile(MaterialDefinition& definition, const MaterialCompileOptions& options) {
    MaterialCompileResult result = compile(definition.graph(), options);
    definition.set_feature_flags(options.feature_flags);
    return definition.apply_compile_result(std::move(result));
}

} // namespace whale::material
