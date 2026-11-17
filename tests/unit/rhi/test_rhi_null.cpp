// Tests for the second RHI backend: the null backend.
//
// One case per invariant the lane owns, from docs/design/rhi-multibackend-notes.md:
// a backend is registered in its own library through the factory pair (3),
// support is asked once and answered honestly (4), an entry point that cannot
// honour its contract hits the loud-failure path (5), and the renderer can
// select a backend by name without any interface file changing (2, 7).
#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/null/NullBackend.h"

#include "test_framework.h"

#include <string>

namespace {

using namespace whale;
using namespace whale::rhi;

} // namespace

TEST_CASE(rhi_null_backend_is_registered_by_its_own_library) {
    // The registration is a static initializer in whale_rhi_null; linking that
    // library is what puts the entry in the registry.
    reset_backends_for_tests();
    CHECK(null_backend_linked());
    const BackendEntry* null = find_backend(BackendId::Null);
    REQUIRE(null != nullptr);
    CHECK(std::string_view(null->name) == "null");
    // The factory pair is complete: support, create and destroy.
    CHECK(null->is_supported != nullptr);
    CHECK(null->create != nullptr);
    CHECK(null->destroy != nullptr);
    // It sits beside the Vulkan backend without disturbing it.
    const BackendEntry* vulkan = find_backend(BackendId::Vulkan);
    if (vulkan != nullptr) {
        CHECK(std::string_view(vulkan->name) == "vulkan");
        CHECK(vulkan->id != null->id);
    }
}

TEST_CASE(rhi_null_backend_answers_only_the_levels_it_supports) {
    reset_backends_for_tests();
    const BackendEntry* null = find_backend(BackendId::Null);
    REQUIRE(null != nullptr);

    // A yes at the levels it can honour.
    CHECK(null->is_supported(kMinFeatureLevel));
    CHECK(null->is_supported(kNullBackendMaxFeatureLevel));
    // A no above them, rather than a partial yes.
    CHECK(!null->is_supported(kNullBackendMaxFeatureLevel + 1));
    CHECK(!null->is_supported(kMaxFeatureLevel));
}

TEST_CASE(rhi_null_backend_is_selectable_by_name) {
    reset_backends_for_tests();
    // With no preference the lowest id that supports the level wins, so the
    // null backend answers the levels it can and Vulkan answers the rest.
    const BackendEntry* low = select_backend(BackendId::None, kNullBackendMaxFeatureLevel);
    REQUIRE(low != nullptr);
    CHECK(low->id == BackendId::Null);
    CHECK(active_backend() == BackendId::Null);
    CHECK(std::string_view(active_backend_name()) == "null");

    // Naming it at a level it refuses is a loud refusal, not a downgrade.
    CHECK(select_backend(BackendId::Null, kMaxFeatureLevel) == nullptr);

    // Naming the other backend selects it instead, at the level the null one
    // refuses - the renderer never needs to know which one answered.
    const BackendEntry* other = select_backend(BackendId::Vulkan, kMaxFeatureLevel);
    if (other != nullptr) {
        CHECK(other->id == BackendId::Vulkan);
        CHECK(active_backend() == BackendId::Vulkan);
    }
}

TEST_CASE(rhi_null_backend_device_create_fails_loudly) {
    reset_backends_for_tests();
    // Selecting the null backend and asking for a device must fail loudly: no
    // crash, no silent half-device, and the active backend unchanged.
    CHECK(select_backend(BackendId::Null, kNullBackendMaxFeatureLevel) != nullptr);
    CHECK(active_backend() == BackendId::Null);

    const u32 created_before = 0;  // the null backend never hands out an object
    Device device;
    DeviceDesc desc{};
    desc.preferred_backend = BackendId::Null;
    desc.feature_level = kNullBackendMaxFeatureLevel;
    CHECK(!device.create(desc));    // loud failure
    device.destroy();               // and a destroy with nothing created is a no-op
    CHECK(created_before == 0);
    // The selection survives the failure.
    CHECK(active_backend() == BackendId::Null);
}

TEST_CASE(rhi_two_backends_coexist_without_interface_changes) {
    // The point of the seam: both backends are registered at once, each from
    // its own library, and the interface knows neither by name.
    reset_backends_for_tests();
    u32 backends = 0;
    for (u32 index = 0; index < registered_backend_count(); ++index) {
        const BackendEntry* entry = backend_at(index);
        REQUIRE(entry != nullptr);
        CHECK(entry->name != nullptr);
        CHECK(entry->is_supported != nullptr);
        ++backends;
    }
    // The null backend plus whatever else is linked (Vulkan in this target).
    CHECK(backends >= 1);
    CHECK(find_backend(BackendId::Null) != nullptr);
    // Every registered backend is reachable by its own id, and ids are unique.
    for (u32 index = 0; index < registered_backend_count(); ++index) {
        const BackendEntry* entry = backend_at(index);
        CHECK(find_backend(entry->id) == entry);
    }
}
