#pragma once

#include <string>
#include <unordered_map>

#include "whale/core/Config.h"
#include "whale/material/MaterialCompiler.h"
#include "whale/material/MaterialInstance.h"

namespace whale::material {

struct MaterialCacheStats {
    u64 hits = 0;
    u64 misses = 0;
    u64 evictions = 0;
    u64 compiles = 0;
};

// Compiled-artifact cache keyed by the source hash (graph + resolved switches + collections +
// target/stage + compiler version). Failed compiles are not cached: diagnostics are cheap to
// reproduce and a transiently invalid graph must not poison the cache. The cache is a strict LRU
// so a long editor session stays bounded.
class MaterialCache {
public:
    explicit MaterialCache(usize capacity = 128);

    [[nodiscard]] MaterialCompileResult compile(const MaterialGraph& graph,
                                                const MaterialCompileOptions& options = {});

    // Compiles through the cache and applies the result to the definition. A successful compile
    // stores the options' feature flags on the definition; a failure keeps the last good plan and
    // marks the definition stale.
    bool compile(MaterialDefinition& definition, const MaterialCompileOptions& options = {});

    [[nodiscard]] bool contains(u64 artifact_key) const;
    [[nodiscard]] usize size() const { return entries_.size(); }
    [[nodiscard]] usize capacity() const { return capacity_; }
    [[nodiscard]] const MaterialCacheStats& stats() const { return stats_; }
    void reset_stats() { stats_ = {}; }
    void clear();

private:
    struct Entry {
        MaterialPlan plan;
        u64 last_used = 0;
    };

    void evict_if_needed();

    usize capacity_ = 128;
    u64 clock_ = 0;
    std::unordered_map<u64, Entry> entries_;
    MaterialCacheStats stats_;
};

} // namespace whale::material
