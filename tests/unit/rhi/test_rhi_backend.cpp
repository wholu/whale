// Tests for the RHI backend seam. One case per invariant the lane owns, from
// docs/design/rhi-multibackend-notes.md: registration is a factory pair,
// selection is one dispatch point, an unsupported level is a loud failure, and
// Device's lifecycle goes through the registry.
//
// The cases count registrations relative to the startup baseline, because real
// backends (Vulkan, null) are already registered when the binary starts. The
// stub uses BackendId::Stub - the id reserved for tests - and each case
// unregisters it at the end so later cases and later tests see the tree they
// expect.
#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/Device.h"

#include "test_framework.h"

#include <atomic>
#include <string>

namespace {

using namespace whale;
using namespace whale::rhi;

std::atomic<u32> g_stub_created{0};
std::atomic<u32> g_stub_destroyed{0};

// The stub answers one level only, so its behaviour is unambiguous.
bool stub_is_supported(u32 feature_level) {
    return feature_level == 3u;
}

void* stub_create(const DeviceDesc&) {
    g_stub_created.fetch_add(1, std::memory_order_relaxed);
    return reinterpret_cast<void*>(0x1000);  // an opaque stand-in
}

void stub_destroy(void* object) {
    if (object != nullptr) {
        g_stub_destroyed.fetch_add(1, std::memory_order_relaxed);
    }
}

BackendEntry make_stub_entry(BackendId id, const char* name) {
    BackendEntry entry{};
    entry.id = id;
    entry.name = name;
    entry.is_supported = stub_is_supported;
    entry.create = stub_create;
    entry.destroy = stub_destroy;
    return entry;
}

u32 add_stub() {
    const u32 before = registered_backend_count();
    CHECK(register_backend(make_stub_entry(BackendId::Stub, "stub")));
    return before;
}

} // namespace

TEST_CASE(rhi_backend_registration_is_a_pair_and_a_name) {
    reset_backends_for_tests();
    const u32 baseline = registered_backend_count();
    add_stub();
    CHECK(registered_backend_count() == baseline + 1);

    const BackendEntry* found = find_backend(BackendId::Stub);
    REQUIRE(found != nullptr);
    CHECK(std::string_view(found->name) == "stub");
    CHECK(found->create == stub_create);
    CHECK(found->destroy == stub_destroy);

    // A duplicate id is refused, and a duplicate name is refused separately.
    CHECK(!register_backend(make_stub_entry(BackendId::Stub, "other")));
    CHECK(!register_backend(make_stub_entry(BackendId::Null, "stub")));
    CHECK(registered_backend_count() == baseline + 1);

    // An incomplete entry is refused rather than half-registered.
    BackendEntry broken{};
    broken.id = BackendId::Null;
    broken.name = "broken";
    CHECK(!register_backend(broken));  // no support probe
    broken.is_supported = stub_is_supported;
    broken.name = nullptr;
    CHECK(!register_backend(broken));  // no name
    CHECK(registered_backend_count() == baseline + 1);

    // Unregistering the stub restores the baseline; a second call is a no-op.
    CHECK(unregister_backend(BackendId::Stub));
    CHECK(!unregister_backend(BackendId::Stub));
    CHECK(registered_backend_count() == baseline);
}

TEST_CASE(rhi_selection_is_one_dispatch_point) {
    reset_backends_for_tests();
    const u32 baseline = registered_backend_count();
    add_stub();

    // Naming the stub selects it at the level it answers; the answer is the one
    // dispatch point, and the active backend follows it.
    const BackendEntry* selected = select_backend(BackendId::Stub, 3u);
    REQUIRE(selected != nullptr);
    CHECK(selected->id == BackendId::Stub);
    CHECK(active_backend() == BackendId::Stub);
    CHECK(std::string_view(active_backend_name()) == "stub");

    // With no preference the stub is not chosen at the level it answers, because
    // a lower id already answers it: the answer is deterministic, and the stub
    // never quietly shadows a real backend.
    const BackendEntry* unpreferred = select_backend(BackendId::None, 3u);
    if (unpreferred != nullptr) {
        CHECK(unpreferred->id != BackendId::Stub);
    }

    // A preferred backend that cannot serve the level fails loudly instead of
    // quietly letting another backend answer, and it does not disturb the
    // active selection.
    REQUIRE(select_backend(BackendId::Stub, 3u) != nullptr);  // the stub again
    CHECK(active_backend() == BackendId::Stub);
    CHECK(select_backend(BackendId::Stub, 5u) == nullptr);
    CHECK(active_backend() == BackendId::Stub);

    // Out-of-range levels are refused before any backend is asked.
    CHECK(select_backend(BackendId::None, 0u) == nullptr);
    CHECK(select_backend(BackendId::None, 99u) == nullptr);

    CHECK(unregister_backend(BackendId::Stub));
    CHECK(registered_backend_count() == baseline);
}

TEST_CASE(rhi_selection_prefers_the_named_backend) {
    reset_backends_for_tests();
    const u32 baseline = registered_backend_count();
    add_stub();

    // Naming the null backend selects it at a level it answers; naming the stub
    // selects the stub at its level. Preference, not priority of discovery.
    const BackendEntry* null_backend = select_backend(BackendId::Null, 2u);
    if (null_backend != nullptr) {
        CHECK(null_backend->id == BackendId::Null);
        CHECK(std::string_view(active_backend_name()) == "null");
    }
    const BackendEntry* stub = select_backend(BackendId::Stub, 3u);
    REQUIRE(stub != nullptr);
    CHECK(stub->id == BackendId::Stub);
    CHECK(active_backend() == BackendId::Stub);

    CHECK(unregister_backend(BackendId::Stub));
    CHECK(registered_backend_count() == baseline);
}

TEST_CASE(rhi_device_create_goes_through_the_registry) {
    reset_backends_for_tests();
    const u32 baseline = registered_backend_count();
    add_stub();
    const u32 created_before = g_stub_created.load();
    const u32 destroyed_before = g_stub_destroyed.load();

    DeviceDesc desc{};
    desc.preferred_backend = BackendId::Stub;
    desc.feature_level = 3;
    {
        Device device;
        // The stub answers support at level 3, so the device is created by it.
        CHECK(device.create(desc));
        CHECK(g_stub_created.load() == created_before + 1);
        CHECK(active_backend() == BackendId::Stub);

        // Destroy hands the object back through the same entry; a second
        // destroy is a no-op, not a double free.
        device.destroy();
        device.destroy();
        CHECK(g_stub_destroyed.load() == destroyed_before + 1);

        // At a level the stub refuses, create() fails loudly and creates
        // nothing new.
        DeviceDesc unsupported{};
        unsupported.preferred_backend = BackendId::Stub;
        unsupported.feature_level = 4;
        CHECK(!device.create(unsupported));
        CHECK(g_stub_created.load() == created_before + 1);
        CHECK(g_stub_destroyed.load() == destroyed_before + 1);
    }

    CHECK(unregister_backend(BackendId::Stub));
    CHECK(registered_backend_count() == baseline);
}

TEST_CASE(rhi_two_real_backends_coexist) {
    // The point of the seam: two backends are registered at once, each from its
    // own library, each reachable by its own id, and the interface names
    // neither. Selection is deterministic by lowest supporting id.
    reset_backends_for_tests();
    CHECK(find_backend(BackendId::Vulkan) != nullptr);
    const BackendEntry* null_backend = find_backend(BackendId::Null);
    REQUIRE(null_backend != nullptr);
    CHECK(std::string_view(null_backend->name) == "null");

    // The null backend answers the low levels; a real backend answers the rest.
    const BackendEntry* low = select_backend(BackendId::None, 2u);
    REQUIRE(low != nullptr);
    CHECK(low->id == BackendId::Null);
    const BackendEntry* high = select_backend(BackendId::None, kMaxFeatureLevel);
    REQUIRE(high != nullptr);
    CHECK(high->id == BackendId::Vulkan);
}
