#pragma once

// Runtime services (architecture step 1: the class model's service level).
//
// A subsystem is a process-lifetime service with an explicit lifecycle, not a global singleton bag. The
// shape comes from what a mature engine's service level actually needs (read at depth 1, no names reused):
// a host decides whether an instance should exist at all, creation happens in a declared order, teardown
// happens in reverse, and the collection owns the object so nothing can reach a half-initialised service
// through a static accessor.
//
// Rules every subclass follows:
//  * `should_create()` may refuse (headless run, cooked build, missing device). Callers must then treat the
//    service as absent, never as a broken one.
//  * `initialize()` returns false and logs why on failure. A service that failed is destroyed, not kept.
//  * `shutdown()` is idempotent; the collection calls it in reverse creation order.
//  * No `instance()` accessor. A subsystem is reached through the collection that owns it, so lifetime is
//    visible at the call site.

#include "whale/core/Config.h"

#include <memory>
#include <string>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace whale {

// Base class. Instances are owned by `SubsystemCollection`; a subclass declares its dependency on another
// subsystem by name in `dependencies()` so creation order is data, not a comment.
class Subsystem {
public:
    Subsystem() = default;
    virtual ~Subsystem() = default;
    Subsystem(const Subsystem&) = delete;
    Subsystem& operator=(const Subsystem&) = delete;
    Subsystem(Subsystem&&) = delete;
    Subsystem& operator=(Subsystem&&) = delete;

    [[nodiscard]] virtual std::string_view name() const = 0;

    // Refusal point. Called by the collection before any allocation; a false answer means "this run does
    // not need me" rather than "I failed".
    [[nodiscard]] virtual bool should_create() const { return true; }

    // Names of subsystems that must be initialised first. Unknown names are ignored, so a service can be
    // shared by hosts that do not provide every dependency.
    [[nodiscard]] virtual std::span<const std::string_view> dependencies() const { return {}; }

    // Returns false on failure; the collection reports the name and drops the instance.
    [[nodiscard]] virtual bool initialize() { return true; }
    virtual void shutdown() {}

private:
    friend class SubsystemCollection;
    bool created_ = false;
    bool initialized_ = false;
};

// Owns subsystems, creates them in dependency order and tears them down in reverse. Not a registry keyed by
// type id: with a handful of services an explicit list keeps creation order and error messages readable,
// and it makes "who owns this pointer" obvious.
class SubsystemCollection {
public:
    SubsystemCollection() = default;
    ~SubsystemCollection() { shutdown_all(); }
    SubsystemCollection(const SubsystemCollection&) = delete;
    SubsystemCollection& operator=(const SubsystemCollection&) = delete;

    // Adds a service. Returns false when it refuses creation (`should_create()`), when an instance with the
    // same name is already registered, or during the initialised state (a service cannot be added after the
    // collection has started, because later services may already depend on its absence).
    [[nodiscard]] bool add(std::unique_ptr<Subsystem> subsystem);

    // Initialises every registered service in dependency order. A service whose dependency failed is not
    // started. Returns the number of services that started; a zero count is not an error (nothing to do).
    [[nodiscard]] u32 initialize_all();

    // Reverse order, idempotent, safe to call twice (destructor does).
    void shutdown_all();

    [[nodiscard]] usize size() const { return entries_.size(); }
    [[nodiscard]] bool started() const { return started_; }
    [[nodiscard]] u32 initialized_count() const;

    // Borrowed lookups. Return null when absent, refused or failed; a caller that needs a service to exist
    // asserts on that rather than dereferencing a broken one.
    [[nodiscard]] Subsystem* find(std::string_view name);
    [[nodiscard]] const Subsystem* find(std::string_view name) const;

    template <typename T> [[nodiscard]] T* find_as(std::string_view name) {
        Subsystem* found = find(name);
        return found != nullptr ? dynamic_cast<T*>(found) : nullptr;
    }

private:
    struct Entry {
        std::unique_ptr<Subsystem> instance;
        bool initialized = false;
    };
    [[nodiscard]] bool dependencies_ready(const Subsystem& subsystem) const;
    [[nodiscard]] bool has_failed_dependency(std::string_view name) const;

    std::vector<Entry> entries_;
    // Names of services that did not start. The instances are gone, so the names are the only way a
    // dependant can learn that what it needs was dropped.
    std::vector<std::string> failed_names_;
    bool started_ = false;
};

} // namespace whale
