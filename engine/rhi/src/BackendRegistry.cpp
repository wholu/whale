#include "whale/rhi/BackendRegistry.h"

#include "whale/core/Log.h"
#include "whale/rhi/Device.h"

#include <vector>

namespace whale::rhi {

namespace {

std::vector<BackendEntry>& entries() {
    // Function-local so registration order is deterministic across translation
    // units, and the registry exists even when no backend is linked.
    static std::vector<BackendEntry> table;
    return table;
}

BackendId g_active = BackendId::None;

} // namespace

bool register_backend(const BackendEntry& entry) {
    if (entry.is_supported == nullptr || entry.name == nullptr) {
        WHALE_LOG_ERROR("rhi", "backend registration refused: missing support probe or name");
        return false;
    }
    for (const BackendEntry& existing : entries()) {
        const bool same_id = existing.id == entry.id;
        const bool same_name = entry.name != nullptr && existing.name != nullptr &&
                               std::string_view(existing.name) == entry.name;
        if (same_id || same_name) {
            WHALE_LOG_ERROR("rhi", "backend registration refused: id {} or name {} is already taken",
                          static_cast<u32>(entry.id), entry.name != nullptr ? entry.name : "?");
            return false;
        }
    }
    entries().push_back(entry);
    WHALE_LOG_INFO("rhi", "backend registered: {} (id {})", entry.name, static_cast<u32>(entry.id));
    return true;
}

u32 registered_backend_count() {
    return static_cast<u32>(entries().size());
}

const BackendEntry* backend_at(u32 index) {
    if (index >= entries().size()) {
        return nullptr;
    }
    return &entries()[static_cast<std::size_t>(index)];
}

const BackendEntry* find_backend(BackendId id) {
    for (const BackendEntry& entry : entries()) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

const BackendEntry* select_backend(BackendId preferred, u32 feature_level) {
    if (feature_level < kMinFeatureLevel || feature_level > kMaxFeatureLevel) {
        WHALE_LOG_ERROR("rhi", "feature level {} is outside {}..{}; no backend can be selected",
                      feature_level, kMinFeatureLevel, kMaxFeatureLevel);
        return nullptr;
    }

    const BackendEntry* fallback = nullptr;
    for (const BackendEntry& entry : entries()) {
        if (preferred != BackendId::None && entry.id != preferred) {
            continue;
        }
        // A preferred backend that does not support the level is a loud
        // failure: the caller asked for it and cannot have it.
        if (preferred != BackendId::None && !entry.is_supported(feature_level)) {
            WHALE_LOG_ERROR("rhi", "backend {} does not support feature level {}", entry.name,
                          feature_level);
            return nullptr;
        }
        if (!entry.is_supported(feature_level)) {
            continue;
        }
        if (fallback == nullptr || entry.id < fallback->id) {
            fallback = &entry;
        }
    }

    if (fallback == nullptr) {
        WHALE_LOG_ERROR("rhi", "no registered backend supports feature level {}", feature_level);
        return nullptr;
    }

    g_active = fallback->id;
    WHALE_LOG_INFO("rhi", "selected backend {} for feature level {}", fallback->name,
                 feature_level);
    return fallback;
}

BackendId active_backend() {
    return g_active;
}

const char* active_backend_name() {
    const BackendEntry* entry = find_backend(g_active);
    return entry != nullptr ? entry->name : "none";
}

bool unregister_backend(BackendId id) {
    if (id == BackendId::None) {
        return false;
    }
    std::vector<BackendEntry>& table = entries();
    for (std::size_t i = 0; i < table.size(); ++i) {
        if (table[i].id == id) {
            const std::string name = table[i].name != nullptr ? table[i].name : "unnamed";
            table.erase(table.begin() + static_cast<std::ptrdiff_t>(i));
            if (g_active == id) {
                g_active = BackendId::None;
            }
            WHALE_LOG_INFO("rhi", "backend unregistered: {} (id {})", name,
                         static_cast<u32>(id));
            return true;
        }
    }
    return false;
}

void reset_backends_for_tests() {
    // Restore the startup snapshot rather than emptying the table: the Vulkan
    // backend registers from a static initializer that cannot be re-run, so an
    // emptying reset would silently disable every GPU test that runs after the
    // first headless one - exactly what it did on this lane's first run (53
    // skipped instead of 11). The snapshot is captured at the first call, which
    // happens after every static initializer has run.
    static std::vector<BackendEntry> startup;
    if (startup.empty()) {
        startup = entries();
    }
    entries() = startup;
    g_active = BackendId::None;
}

} // namespace whale::rhi
