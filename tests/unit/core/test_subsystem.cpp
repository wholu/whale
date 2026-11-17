// test_subsystem.cpp - architecture step 1: the service level.
//
// A service collection earns its keep on three behaviours that are invisible until something breaks:
// a service that refuses creation must simply be absent, a dependency must start before its dependant, and
// a service that fails to initialise must not be reachable afterwards. Each gate below pins one of them,
// plus teardown order, because a service that owns a device or a thread crash at exit when it is torn down
// in the wrong order.

#include "whale/core/Subsystem.h"
#include "test_framework.h"

#include <string>
#include <vector>

using namespace whale;

namespace {

struct Trace {
    std::vector<std::string> started;
    std::vector<std::string> stopped;
};

class FakeService : public Subsystem {
public:
    FakeService(std::string name, Trace& trace) : name_(std::move(name)), trace_(&trace) {}
    [[nodiscard]] std::string_view name() const override { return name_; }
    [[nodiscard]] bool initialize() override {
        if (fails) {
            return false;
        }
        trace_->started.push_back(name_);
        return true;
    }
    void shutdown() override { trace_->stopped.push_back(name_); }

    bool refuses = false;
    bool fails = false;
    std::vector<std::string_view> deps;
    [[nodiscard]] bool should_create() const override { return !refuses; }
    [[nodiscard]] std::span<const std::string_view> dependencies() const override { return deps; }

private:
    std::string name_;
    Trace* trace_;
};

} // namespace

// A service that declines this run must not be registered: a headless or cooked host then finds it absent
// instead of finding a half-built one.
TEST_CASE(subsystem_collection_drops_services_that_refuse_their_run) {
    Trace trace;
    SubsystemCollection collection;
    auto refusing = std::make_unique<FakeService>("render", trace);
    refusing->refuses = true;
    REQUIRE(!collection.add(std::move(refusing)));
    REQUIRE(collection.size() == 0u);
    REQUIRE(collection.find("render") == nullptr);

    REQUIRE(collection.add(std::make_unique<FakeService>("audio", trace)));
    REQUIRE(collection.size() == 1u);
    REQUIRE(collection.initialized_count() == 0u); // adding does not start
}

// Creation order is data: a service that names a dependency registered *after* it must still start second,
// and the collection must not start the dependant while the dependency is missing.
TEST_CASE(subsystem_collection_starts_in_dependency_order) {
    Trace trace;
    SubsystemCollection collection;
    auto reader = std::make_unique<FakeService>("scene", trace);
    reader->deps = {"rhi"};
    REQUIRE(collection.add(std::move(reader)));
    REQUIRE(collection.add(std::make_unique<FakeService>("rhi", trace)));

    REQUIRE(collection.initialize_all() == 2u);
    const std::vector<std::string> expected{"rhi", "scene"};
    REQUIRE(trace.started == expected);
    REQUIRE(collection.find("scene") != nullptr);
}

// A failed service is dropped, and its dependants never start. Keeping it would let a caller use a service
// whose initialise() returned false.
TEST_CASE(subsystem_collection_drops_a_service_that_fails_to_initialise) {
    Trace trace;
    SubsystemCollection collection;
    auto device = std::make_unique<FakeService>("rhi", trace);
    device->fails = true;
    REQUIRE(collection.add(std::move(device)));
    auto dependant = std::make_unique<FakeService>("renderer", trace);
    dependant->deps = {"rhi"};
    REQUIRE(collection.add(std::move(dependant)));

    REQUIRE(collection.initialize_all() == 0u);
    REQUIRE(collection.find("rhi") == nullptr);
    REQUIRE(collection.find("renderer") == nullptr);
    REQUIRE(trace.started.empty());
}

// Teardown is reverse creation order and idempotent: a service may own a device another one used, so the
// last one started is the first one stopped.
TEST_CASE(subsystem_collection_shuts_down_in_reverse_order_and_twice_safely) {
    Trace trace;
    {
        SubsystemCollection collection;
        REQUIRE(collection.add(std::make_unique<FakeService>("rhi", trace)));
        REQUIRE(collection.add(std::make_unique<FakeService>("renderer", trace)));
        REQUIRE(collection.add(std::make_unique<FakeService>("editor", trace)));
        REQUIRE(collection.initialize_all() == 3u);
    }
    const std::vector<std::string> expected{"editor", "renderer", "rhi"};
    REQUIRE(trace.stopped == expected);

    trace.stopped.clear();
    SubsystemCollection again;
    REQUIRE(again.add(std::make_unique<FakeService>("rhi", trace)));
    REQUIRE(again.initialize_all() == 1u);
    again.shutdown_all();
    again.shutdown_all();
    REQUIRE(trace.stopped.size() == 1u);
}

// A service cannot join after the collection has started: later services may already have concluded it is
// absent, so accepting it would make the dependency graph a lie.
TEST_CASE(subsystem_collection_refuses_late_registration) {
    Trace trace;
    SubsystemCollection collection;
    REQUIRE(collection.add(std::make_unique<FakeService>("rhi", trace)));
    REQUIRE(collection.initialize_all() == 1u);
    REQUIRE(!collection.add(std::make_unique<FakeService>("late", trace)));
    REQUIRE(collection.find("late") == nullptr);

    auto typed = collection.find_as<FakeService>("rhi");
    REQUIRE(typed != nullptr);
    REQUIRE(collection.find_as<FakeService>("missing") == nullptr);
}
