#include "whale/input/ActionMap.h"
#include "test_framework.h"
#include "test_paths.h"

#include <filesystem>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::input;

namespace {

bool same_source(const InputSource& lhs, const InputSource& rhs) {
    return lhs.kind == rhs.kind && lhs.code == rhs.code && lhs.scale == rhs.scale && lhs.axis == rhs.axis;
}

bool same_action(const ActionDef& lhs, const ActionDef& rhs) {
    if (lhs.name != rhs.name || lhs.kind != rhs.kind || lhs.press_threshold != rhs.press_threshold ||
        lhs.deadzone.inner != rhs.deadzone.inner || lhs.deadzone.outer != rhs.deadzone.outer ||
        lhs.deadzone.per_axis != rhs.deadzone.per_axis || lhs.deadzone_enabled != rhs.deadzone_enabled ||
        lhs.smoothing_tau != rhs.smoothing_tau || lhs.normalize != rhs.normalize ||
        lhs.repeat.enabled != rhs.repeat.enabled || lhs.repeat.initial_delay != rhs.repeat.initial_delay ||
        lhs.repeat.interval != rhs.repeat.interval || lhs.bindings.size() != rhs.bindings.size() ||
        lhs.chords.size() != rhs.chords.size()) {
        return false;
    }
    for (usize index = 0; index < lhs.bindings.size(); ++index) {
        if (!same_source(lhs.bindings[index].source, rhs.bindings[index].source) ||
            lhs.bindings[index].modifiers != rhs.bindings[index].modifiers) {
            return false;
        }
    }
    for (usize index = 0; index < lhs.chords.size(); ++index) {
        const ChordBinding& left = lhs.chords[index];
        const ChordBinding& right = rhs.chords[index];
        if (left.modifiers != right.modifiers || left.axis != right.axis || left.scale != right.scale ||
            left.parts.size() != right.parts.size()) {
            return false;
        }
        for (usize part = 0; part < left.parts.size(); ++part) {
            if (!same_source(left.parts[part], right.parts[part])) {
                return false;
            }
        }
    }
    return true;
}

bool same_map(const ActionMap& lhs, const ActionMap& rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (usize index = 0; index < lhs.size(); ++index) {
        if (!same_action(lhs.actions()[index], rhs.actions()[index])) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE(input_bindings_roundtrip_binary) {
    ActionMap original;
    original.install_defaults();

    ActionDef* custom = original.add_action("Custom", ActionKind::Axis1D);
    custom->deadzone = AxisDeadzone{0.1f, 0.9f, true};
    custom->deadzone_enabled = false;
    custom->smoothing_tau = 0.25f;
    custom->normalize = false;
    custom->repeat = RepeatPolicy{true, 0.5f, 0.125f};
    custom->press_threshold = 0.65f;
    custom->bind_key(Key::Q, modifier_mask(ModifierAlt) | modifier_mask(ModifierShift));
    custom->bind(InputSource::gamepad_axis(GamepadAxis::LeftTrigger, -1.0f, 1), modifier_mask(ModifierCtrl));
    custom->bind_chord({InputSource::key(Key::Q), InputSource::key(Key::W)}, modifier_mask(ModifierShift), 1,
                       0.5f);

    std::vector<u8> encoded;
    REQUIRE(original.serialize(encoded));
    CHECK(!encoded.empty());
    CHECK(encoded.size() > 8);

    ActionMap loaded;
    std::string error;
    REQUIRE(loaded.deserialize(encoded, &error));
    CHECK(error.empty());
    CHECK(same_map(original, loaded));

    // A second serialization of the loaded map is byte-identical.
    std::vector<u8> reencoded;
    REQUIRE(loaded.serialize(reencoded));
    CHECK(encoded == reencoded);
}

TEST_CASE(input_bindings_reject_corrupt_data) {
    ActionMap source;
    source.install_defaults();
    std::vector<u8> encoded;
    REQUIRE(source.serialize(encoded));

    ActionMap target;
    target.add_action("Keep")->bind_key(Key::K);
    std::string error;

    CHECK(!target.deserialize({}, &error));
    CHECK(target.size() == 1);
    CHECK(target.find("Keep") != nullptr);

    std::vector<u8> bad_magic = encoded;
    bad_magic[0] ^= 0xFFu;
    CHECK(!target.deserialize(bad_magic, &error));
    CHECK(target.size() == 1);

    std::vector<u8> truncated(encoded.begin(), encoded.begin() + static_cast<isize>(encoded.size() / 2));
    CHECK(!target.deserialize(truncated, &error));
    CHECK(target.size() == 1);

    std::vector<u8> trailing = encoded;
    trailing.push_back(0x42u);
    CHECK(!target.deserialize(trailing, &error));
    CHECK(target.size() == 1);

    // Corrupting a source kind is rejected rather than producing an
    // out-of-range enum that would be dereferenced later.
    std::vector<u8> bad_version = encoded;
    bad_version[4] = 0x7Fu;
    bad_version[5] = 0x00u;
    CHECK(!target.deserialize(bad_version, &error));
    CHECK(target.size() == 1);
}

TEST_CASE(input_bindings_file_roundtrip) {
    ActionMap original;
    original.install_defaults();
    original.add_action("Console")->bind_key(Key::Grave);

    const std::filesystem::path path =
        test::process_temp_directory("whale_input_bindings_test") / "bindings.bin";
    std::string error;
    REQUIRE(original.save_to_file(path.string(), &error));
    CHECK(error.empty());

    ActionMap loaded;
    REQUIRE(loaded.load_from_file(path.string(), &error));
    CHECK(error.empty());
    CHECK(same_map(original, loaded));

    std::filesystem::remove(path);

    CHECK(!loaded.load_from_file(path.string(), &error));
    CHECK(!error.empty());
}

TEST_CASE(input_action_map_lookup_and_removal) {
    ActionMap map;
    ActionDef* jump = map.add_action("Jump");
    REQUIRE(jump != nullptr);
    CHECK(map.add_action("Jump") == jump);
    CHECK(map.size() == 1);
    CHECK(map.index_of("Jump") == 0);
    CHECK(map.index_of("Missing") == static_cast<usize>(-1));
    CHECK(map.find("Missing") == nullptr);
    CHECK(map.remove_action("Jump"));
    CHECK(!map.remove_action("Jump"));
    CHECK(map.empty());

    map.install_defaults();
    CHECK(map.revision() > 0);
    map.clear();
    CHECK(map.empty());
}
