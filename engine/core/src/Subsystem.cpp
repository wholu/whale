#include "whale/core/Subsystem.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale {

bool SubsystemCollection::add(std::unique_ptr<Subsystem> subsystem) {
    if (subsystem == nullptr || started_) {
        return false;
    }
    if (find(subsystem->name()) != nullptr) {
        WHALE_LOG_WARN("subsystem", "refusing duplicate service '{}'", subsystem->name());
        return false;
    }
    if (!subsystem->should_create()) {
        WHALE_LOG_INFO("subsystem", "service '{}' declined to be created in this run", subsystem->name());
        return false;
    }
    Entry entry;
    entry.instance = std::move(subsystem);
    entry.instance->created_ = true;
    entries_.push_back(std::move(entry));
    return true;
}

u32 SubsystemCollection::initialize_all() {
    started_ = true;
    u32 started_count = 0;
    // Repeated passes so a service can name a dependency registered later in the list; a pass that starts
    // nothing ends the loop, which also bounds it when a dependency cycle exists.
    bool progressed = true;
    while (progressed) {
        progressed = false;
        for (Entry& entry : entries_) {
            // A service dropped by an earlier pass has no instance left; iterating into it would be a
            // null dereference on the very path this collection exists to make safe.
            if (entry.initialized || entry.instance == nullptr) {
                continue;
            }
            Subsystem& subsystem = *entry.instance;
            if (!dependencies_ready(subsystem)) {
                continue;
            }
            if (!subsystem.initialize()) {
                WHALE_LOG_ERROR("subsystem", "service '{}' failed to initialise; dropping it",
                              subsystem.name());
                // A service that failed is removed rather than kept half-alive, so no caller can find it.
                entry.initialized = false;
                failed_names_.emplace_back(subsystem.name());
                entry.instance.reset();
                progressed = true;
                continue;
            }
            entry.initialized = true;
            entry.instance->initialized_ = true;
            ++started_count;
            progressed = true;
        }
    }
    // A service whose dependency failed to start is dropped, transitively: leaving it registered would let
    // a caller find and use a service that was never initialised, which is the failure this collection is
    // supposed to make impossible.
    bool dropped = true;
    while (dropped) {
        dropped = false;
        for (Entry& entry : entries_) {
            if (entry.instance == nullptr || entry.initialized) {
                continue;
            }
            for (const std::string_view dependency : entry.instance->dependencies()) {
                const Subsystem* provider = find(dependency);
                if (provider == nullptr && has_failed_dependency(dependency)) {
                    WHALE_LOG_WARN("subsystem",
                                 "service '{}' dropped because dependency '{}' did not start",
                                 entry.instance->name(), dependency);
                    failed_names_.emplace_back(entry.instance->name());
                    entry.instance.reset();
                    dropped = true;
                    break;
                }
            }
        }
    }
    for (const Entry& entry : entries_) {
        if (!entry.initialized && entry.instance != nullptr) {
            WHALE_LOG_WARN("subsystem", "service '{}' did not start (unmet dependency)",
                         entry.instance->name());
        }
    }
    return started_count;
}

void SubsystemCollection::shutdown_all() {
    // Reverse creation order: a service may hold resources another one produced.
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        Entry& entry = *it;
        if (entry.instance == nullptr || !entry.initialized) {
            continue;
        }
        entry.instance->shutdown();
        entry.initialized = false;
        entry.instance->initialized_ = false;
        if (!started_) {
            entry.instance.reset();
        }
    }
    entries_.clear();
    started_ = false;
}

u32 SubsystemCollection::initialized_count() const {
    return static_cast<u32>(std::count_if(entries_.begin(), entries_.end(),
                                          [](const Entry& entry) { return entry.initialized; }));
}

Subsystem* SubsystemCollection::find(std::string_view name) {
    for (Entry& entry : entries_) {
        if (entry.instance != nullptr && entry.instance->name() == name) {
            return entry.instance.get();
        }
    }
    return nullptr;
}

const Subsystem* SubsystemCollection::find(std::string_view name) const {
    for (const Entry& entry : entries_) {
        if (entry.instance != nullptr && entry.instance->name() == name) {
            return entry.instance.get();
        }
    }
    return nullptr;
}

bool SubsystemCollection::has_failed_dependency(std::string_view name) const {
    // A service that was dropped (its initialise() failed, or its own dependency did) is remembered only by
    // name, because the instance is gone: that is exactly what makes the cascade detectable.
    return std::any_of(failed_names_.begin(), failed_names_.end(),
                       [name](const std::string& failed) { return failed == name; });
}

bool SubsystemCollection::dependencies_ready(const Subsystem& subsystem) const {
    for (const std::string_view dependency : subsystem.dependencies()) {
        bool satisfied = false;
        for (const Entry& entry : entries_) {
            if (entry.instance == nullptr || entry.instance->name() != dependency) {
                continue;
            }
            satisfied = entry.initialized;
            break;
        }
        if (!satisfied) {
            return false;
        }
    }
    return true;
}

} // namespace whale
