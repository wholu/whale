#include "whale/game/InputMapping.h"
#include "whale/input/ActionMap.h"
#include "whale/input/InputSystem.h"
#include "test_framework.h"

#include <string_view>
#include <vector>

using namespace whale;
using namespace whale::input;

namespace {

// One process-wide gate and additive process-wide diagnostics: each case
// snapshots/restores them so cases can run in any order.
struct RebindGuard {
    explicit RebindGuard(bool enabled)
        : previous_enabled_(ActionMap::rebind_tracking_enabled()),
          previous_dirty_(ActionMap::dirty_observer()),
          previous_rearm_(InputSystem::rearm_observer()) {
        ActionMap::set_rebind_tracking_enabled(enabled);
        ActionMap::set_dirty_observer(nullptr);
        InputSystem::set_rearm_observer(nullptr);
        ActionMap::reset_rebind_counters();
        InputSystem::reset_rearm_counters();
    }
    ~RebindGuard() {
        ActionMap::set_rebind_tracking_enabled(previous_enabled_);
        ActionMap::set_dirty_observer(previous_dirty_);
        InputSystem::set_rearm_observer(previous_rearm_);
        ActionMap::reset_rebind_counters();
        InputSystem::reset_rearm_counters();
    }

    RebindGuard(const RebindGuard&) = delete;
    RebindGuard& operator=(const RebindGuard&) = delete;

private:
    bool previous_enabled_ = false;
    ActionMap::DirtyObserver previous_dirty_ = nullptr;
    InputSystem::RearmObserver previous_rearm_ = nullptr;
};

u64 g_dirty_calls = 0;
u64 g_rearm_calls = 0;

void count_dirty(std::string_view, u64) noexcept { ++g_dirty_calls; }
void count_rearm(const ActionMap*, u64, u64) noexcept { ++g_rearm_calls; }

void frame(InputSystem& system) {
    system.begin_frame();
    system.update(1.0f / 60.0f);
}

} // namespace

TEST_CASE(action_map_rebind_gate_off_parity) {
    RebindGuard guard(false);

    ActionMap map;
    game::install_gameplay_bindings(map);

    const char* expected_names[] = {"Move",          "Look",       "Jump",     "Sprint",
                                    "Fire",          "AltFire",    "Interact", "Pause",
                                    "Submit",        "Cancel",     "Screenshot", "Zoom",
                                    "VehicleToggle", "ToggleFullscreen"};
    const usize expected_bindings[] = {14, 4, 2, 3, 2, 2, 2, 2, 2, 2, 0, 1, 1, 1};
    constexpr usize kExpectedCount = sizeof(expected_names) / sizeof(expected_names[0]);

    REQUIRE(map.size() == kExpectedCount);
    for (usize index = 0; index < kExpectedCount; ++index) {
        CHECK(map.actions()[index].name == expected_names[index]);
        CHECK(map.actions()[index].bindings.size() == expected_bindings[index]);
    }
    // install_defaults = initial 1 + clear + 11 add_action + final bump;
    // install_gameplay_bindings adds Zoom/VehicleToggle/ToggleFullscreen = 17.
    CHECK(map.revision() == 17u);
    CHECK(ActionMap::dirty_events() == 0u);
    CHECK(ActionMap::no_op_silences() == 0u);
    CHECK(InputSystem::rebuilds() == 0u);
}

TEST_CASE(action_map_rebind_direct_bind_dirties_once) {
    RebindGuard guard(true);

    ActionMap map;
    game::install_gameplay_bindings(map);
    ActionMap::reset_rebind_counters();
    g_dirty_calls = 0;
    ActionMap::set_dirty_observer(count_dirty);

    const u64 before = map.revision();
    ActionDef* zoom = map.find("Zoom");
    REQUIRE(zoom != nullptr);
    const usize binding_count = zoom->bindings.size();

    // A real in-place binding edit through the live handle.
    zoom->bind(InputSource::key(Key::Z));

    CHECK(map.revision() == before + 1u);
    CHECK(zoom->bindings.size() == binding_count + 1u);
    CHECK(ActionMap::dirty_events() == 1u);
    CHECK(g_dirty_calls == 1u);

    // Reading a settled revision twice must not re-count the same edit.
    CHECK(map.revision() == before + 1u);
    CHECK(ActionMap::dirty_events() == 1u);
}

TEST_CASE(action_map_rebind_no_ops_are_silent) {
    RebindGuard guard(true);

    ActionMap map;
    map.add_action("Jump")->bind_key(Key::Space);
    (void)map.add_action("Empty");
    map.flush_direct_edits();
    InputSystem system(&map);
    ActionMap::reset_rebind_counters();
    InputSystem::reset_rearm_counters();

    const u64 before = map.revision();
    CHECK(map.clear_bindings("Empty"));              // empty clear
    CHECK(map.set_binding("Jump", 0, InputSource::key(Key::Space))); // identical remap
    CHECK(!map.remove_binding("Jump", 5));           // missing mapping

    CHECK(map.revision() == before);
    CHECK(ActionMap::dirty_events() == 0u);
    CHECK(InputSystem::rebuilds() == 0u);
    CHECK(ActionMap::no_op_silences() >= 3u);

    // A genuine no-op reattach must not disturb live edge state.
    frame(system);
    system.begin_frame();
    system.set_key(Key::Space, true);
    system.update(1.0f / 60.0f);
    REQUIRE(system.action_down("Jump"));
    system.set_action_map(&map);
    CHECK(InputSystem::rebuilds() == 0u);
    CHECK(InputSystem::no_op_reattaches() == 1u);
    CHECK(system.action_down("Jump"));
}

TEST_CASE(action_map_rebind_same_pointer_rearms_consumer) {
    {
        RebindGuard guard(true);
        ActionMap map;
        map.add_action("Jump")->bind_key(Key::Space);
        InputSystem system(&map); // anchors the observed revision at attach

        frame(system);
        system.begin_frame();
        system.set_key(Key::Space, true);
        system.update(1.0f / 60.0f);
        REQUIRE(system.action_down("Jump"));

        ActionMap::reset_rebind_counters();
        InputSystem::reset_rearm_counters();
        g_rearm_calls = 0;
        InputSystem::set_rearm_observer(count_rearm);

        // Rebind that source in place, then re-hand the SAME map to the system.
        CHECK(map.set_binding("Jump", 0, InputSource::key(Key::Z)));
        system.set_action_map(&map);
        CHECK(InputSystem::rebuilds() == 1u);
        CHECK(g_rearm_calls == 1u);
        CHECK(!system.action_down("Jump"));

        // A further attach with an unchanged revision is silent and leaves a
        // fresh press intact.
        frame(system);
        system.begin_frame();
        system.set_key(Key::Z, true);
        system.update(1.0f / 60.0f);
        REQUIRE(system.action_down("Jump"));
        system.set_action_map(&map);
        CHECK(InputSystem::rebuilds() == 1u);
        CHECK(InputSystem::no_op_reattaches() == 1u);
        CHECK(system.action_down("Jump"));
    }

    {
        RebindGuard guard(false); // legacy keeps the stale down flag
        ActionMap map;
        map.add_action("Jump")->bind_key(Key::Space);
        InputSystem system(&map);

        frame(system);
        system.begin_frame();
        system.set_key(Key::Space, true);
        system.update(1.0f / 60.0f);
        REQUIRE(system.action_down("Jump"));

        CHECK(map.set_binding("Jump", 0, InputSource::key(Key::Z)));
        system.set_action_map(&map);
        CHECK(InputSystem::rebuilds() == 0u);
        CHECK(system.action_down("Jump"));
    }
}

TEST_CASE(action_map_rebind_shipped_path_matches_named_mutators) {
    RebindGuard guard(true);

    ActionMap shipped;
    game::install_gameplay_bindings(shipped);

    ActionMap named;
    named.install_defaults();
    ActionDef* zoom = named.add_action("Zoom", ActionKind::Axis1D);
    zoom->deadzone_enabled = false;
    zoom->normalize = false;
    REQUIRE(named.add_binding("Zoom", InputSource::mouse_wheel(1.0f)));
    REQUIRE(named.add_action("VehicleToggle") != nullptr);
    REQUIRE(named.add_binding("VehicleToggle", InputSource::key(Key::V)));
    REQUIRE(named.add_action("ToggleFullscreen") != nullptr);
    REQUIRE(named.add_binding("ToggleFullscreen", InputSource::key(Key::F11)));

    CHECK(shipped.size() == named.size());
    CHECK(shipped.revision() == named.revision());
    std::vector<u8> shipped_bytes;
    std::vector<u8> named_bytes;
    REQUIRE(shipped.serialize(shipped_bytes));
    REQUIRE(named.serialize(named_bytes));
    CHECK(shipped_bytes == named_bytes);

    // The three late in-place edits are still read through the shipped path.
    InputSystem system(&shipped);
    system.begin_frame();
    system.add_mouse_wheel(1.0f);
    system.set_key(Key::V, true);
    system.set_key(Key::F11, true);
    system.update(1.0f / 60.0f);

    CHECK_NEAR(game::read_camera_intent(system).zoom, 1.0, 1.0e-6);
    CHECK(game::read_vehicle_intent(system).toggle);
    CHECK(game::read_options_intent(system).toggle_fullscreen);
    // read_player_intent has no Zoom/VehicleToggle field; it must still work.
    const game::PlayerIntent player = game::read_player_intent(system);
    CHECK(!player.jump);
    CHECK(!player.move.x && !player.move.y);
}
