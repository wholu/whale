#include "whale/ai/Blackboard.h"
#include "test_framework.h"

#include <string>
#include <vector>

namespace {

using whale::Vec3;
using whale::ai::Blackboard;
using whale::ai::BlackboardDefinition;
using whale::ai::BlackboardKeyType;
using whale::ai::BlackboardValue;

BlackboardDefinition make_definition() {
    BlackboardDefinition definition;
    definition.add("ready", BlackboardKeyType::Bool);
    definition.add("count", BlackboardKeyType::Int, BlackboardValue::make_int(3));
    definition.add("speed", BlackboardKeyType::Float, BlackboardValue::make_float(1.5f));
    definition.add("target", BlackboardKeyType::Vec3);
    definition.add("enemy", BlackboardKeyType::Entity);
    definition.add("label", BlackboardKeyType::String, BlackboardValue::make_string("idle"));
    return definition;
}

} // namespace

TEST_CASE(ai_blackboard_typed_defaults_and_access) {
    const BlackboardDefinition definition = make_definition();
    Blackboard blackboard(&definition);

    REQUIRE(blackboard.definition() == &definition);
    REQUIRE(blackboard.values().size() == 6);
    for (whale::usize index = 0; index < definition.size(); ++index) {
        CHECK(blackboard.values()[index] == definition.keys()[index].default_value);
    }

    bool ready = true;
    CHECK(blackboard.get_bool("ready", ready));
    CHECK(!ready);

    whale::i64 count = 0;
    CHECK(blackboard.get_int("count", count));
    CHECK(count == 3);

    whale::f32 speed = 0.0f;
    CHECK(blackboard.get_float("speed", speed));
    CHECK_NEAR(speed, 1.5f, 1.0e-5f);

    std::string label;
    CHECK(blackboard.get_string("label", label));
    CHECK(label == "idle");

    // Defaults are present but not "set" until a write happens.
    CHECK(!blackboard.is_set("ready"));
    CHECK(blackboard.set_bool("ready", true));
    CHECK(blackboard.is_set("ready"));

    // Wrong type and unknown key are rejected without mutating the value.
    CHECK(!blackboard.set_int("ready", 7));
    CHECK(!blackboard.set_bool("missing", true));
    CHECK(!blackboard.has_key("missing"));
    CHECK(blackboard.key_type("target") == BlackboardKeyType::Vec3);

    CHECK(blackboard.set_vec3("target", Vec3{1.0f, 2.0f, 3.0f}));
    Vec3 target;
    CHECK(blackboard.get_vec3("target", target));
    CHECK_NEAR(target.x, 1.0f, 1.0e-5f);
    CHECK_NEAR(target.y, 2.0f, 1.0e-5f);
    CHECK_NEAR(target.z, 3.0f, 1.0e-5f);

    CHECK(blackboard.set_entity("enemy", 42));
    whale::u64 enemy = 0;
    CHECK(blackboard.get_entity("enemy", enemy));
    CHECK(enemy == 42);
}

TEST_CASE(ai_blackboard_instances_are_independent) {
    const BlackboardDefinition definition = make_definition();
    Blackboard first(&definition);
    Blackboard second(&definition);

    REQUIRE(first.set_int("count", 11));
    CHECK(!second.is_set("count"));
    whale::i64 value = 0;
    REQUIRE(second.get_int("count", value));
    CHECK(value == 3);

    first.reset_to_defaults();
    CHECK(!first.is_set("count"));
    REQUIRE(first.get_int("count", value));
    CHECK(value == 3);
}

TEST_CASE(ai_blackboard_observers_fire_on_change_in_order) {
    const BlackboardDefinition definition = make_definition();
    Blackboard blackboard(&definition);

    std::vector<std::string> trace;
    const whale::u32 first = blackboard.add_observer(
        "count", [&](Blackboard&, std::string_view key, const BlackboardValue& old_value,
                     const BlackboardValue& new_value) {
            trace.push_back("first:" + std::string(key) + ":" +
                            std::to_string(old_value.int_value) + "->" +
                            std::to_string(new_value.int_value));
        });
    const whale::u32 second = blackboard.add_observer(
        "count", [&](Blackboard&, std::string_view, const BlackboardValue&,
                     const BlackboardValue& new_value) {
            trace.push_back("second:" + std::to_string(new_value.int_value));
        });

    REQUIRE(first != 0);
    REQUIRE(second != 0);
    REQUIRE(blackboard.observer_count() == 2);

    REQUIRE(blackboard.set_int("count", 9));
    REQUIRE(trace.size() == 2);
    CHECK(trace[0] == "first:count:3->9");
    CHECK(trace[1] == "second:9");

    // Writing the same value marks the key as set but is not a change.
    trace.clear();
    blackboard.reset_to_defaults();
    REQUIRE(blackboard.set_int("count", 3));
    CHECK(trace.empty());

    trace.clear();
    REQUIRE(blackboard.remove_observer(first));
    CHECK(!blackboard.remove_observer(first));
    REQUIRE(blackboard.set_int("count", 12));
    REQUIRE(trace.size() == 1);
    CHECK(trace[0] == "second:12");

    blackboard.clear_observers();
    trace.clear();
    REQUIRE(blackboard.set_int("count", 13));
    CHECK(trace.empty());
}

TEST_CASE(ai_blackboard_mutual_observers_stop_at_depth_limit) {
    const BlackboardDefinition definition = make_definition();
    Blackboard blackboard(&definition);

    whale::u32 count_calls = 0;
    whale::u32 label_calls = 0;
    (void)blackboard.add_observer(
        "count", [&](Blackboard& board, std::string_view, const BlackboardValue&,
                     const BlackboardValue& new_value) {
            ++count_calls;
            (void)board.set_float("speed", new_value.int_value + 1.0f);
        });
    (void)blackboard.add_observer(
        "speed", [&](Blackboard& board, std::string_view, const BlackboardValue&,
                     const BlackboardValue& new_value) {
            ++label_calls;
            (void)board.set_int("count", static_cast<whale::i64>(new_value.float_value) + 1);
        });

    REQUIRE(blackboard.set_int("count", 1));
    // Each write dispatches the other observer once. The cap stops the cycle
    // before the stack can grow without bound; 16 frames total includes the
    // outermost notify.
    CHECK(count_calls + label_calls == whale::ai::kMaxObserverDepth);
    CHECK(count_calls > 0u);
    CHECK(label_calls > 0u);
}

TEST_CASE(ai_blackboard_observer_can_write_another_key) {
    const BlackboardDefinition definition = make_definition();
    Blackboard blackboard(&definition);

    whale::u32 writes = 0;
    (void)blackboard.add_observer(
        "count", [&](Blackboard& board, std::string_view, const BlackboardValue&,
                     const BlackboardValue& new_value) {
            if (new_value.int_value > 10) {
                ++writes;
                (void)board.set_string("label", "high");
            }
        });

    REQUIRE(blackboard.set_int("count", 11));
    std::string label;
    REQUIRE(blackboard.get_string("label", label));
    CHECK(label == "high");
    CHECK(writes == 1);
}
