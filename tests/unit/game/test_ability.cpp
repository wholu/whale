#include "whale/game/ability/AbilityAttributes.h"
#include "whale/game/ability/AbilitySystem.h"
#include "whale/game/ability/AbilityTags.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::game::ability;

namespace {

TagContainer make_tags(std::initializer_list<TagId> tags) {
    TagContainer container;
    for (TagId tag : tags) {
        container.add(tag);
    }
    return container;
}

bool has_event(const std::vector<AbilityEvent>& events, AbilityEventType type,
               PredictionKey key = kInvalidPredictionKey) {
    return std::any_of(events.begin(), events.end(), [&](const AbilityEvent& event) {
        return event.type == type && (key == kInvalidPredictionKey || event.prediction_key == key);
    });
}

// Shared fixture: attributes, hierarchical tags, an instant/duration/periodic
// effect set, and the gate's dash/fire abilities.
struct Fixture {
    AbilitySystem system;
    AttributeId health = kInvalidAttribute;
    AttributeId mana = kInvalidAttribute;
    AttributeId stamina = kInvalidAttribute;
    TagId grounded = kInvalidTag;
    TagId armed = kInvalidTag;
    TagId stunned = kInvalidTag;
    TagId burning = kInvalidTag;
    TagId dashing = kInvalidTag;
    TagId casting = kInvalidTag;
    EffectId buff = kInvalidEffect;
    EffectId burn = kInvalidEffect;
    EffectId regen = kInvalidEffect;
    EffectId focus = kInvalidEffect;
    AbilityHandle dash = kInvalidAbilityHandle;
    AbilityHandle fire = kInvalidAbilityHandle;

    explicit Fixture(bool authoritative = true) : system(60) {
        system.set_authoritative(authoritative);
        health = system.register_attribute("Health", 100.0f, 0.0f, 200.0f);
        mana = system.register_attribute("Mana", 50.0f, 0.0f, 100.0f);
        stamina = system.register_attribute("Stamina", 100.0f, 0.0f, 100.0f);

        grounded = system.tag("State.Grounded");
        armed = system.tag("State.Armed");
        stunned = system.tag("Status.Stunned");
        burning = system.tag("Status.Burning");
        dashing = system.tag("Status.Dashing");
        casting = system.tag("Status.Casting");

        EffectDefinition buff_def;
        buff_def.name = "Buff.Health";
        buff_def.duration = EffectDuration::Duration;
        buff_def.duration_ticks = 20;
        buff_def.modifiers.push_back(AttributeModifier{health, ModifierOp::Add, 10.0f});
        buff = system.register_effect(std::move(buff_def));

        EffectDefinition burn_def;
        burn_def.name = "Debuff.Burn";
        burn_def.duration = EffectDuration::Duration;
        burn_def.duration_ticks = 30;
        burn_def.period_ticks = 10;
        burn_def.execute_on_apply = true;
        burn_def.granted_tags = make_tags({burning});
        burn_def.periodic_modifiers.push_back(AttributeModifier{health, ModifierOp::Add, -5.0f});
        burn = system.register_effect(std::move(burn_def));

        EffectDefinition regen_def;
        regen_def.name = "Buff.Regen";
        regen_def.duration = EffectDuration::Duration;
        regen_def.duration_ticks = 20;
        regen_def.max_stacks = 3;
        regen_def.modifiers.push_back(AttributeModifier{health, ModifierOp::Add, 2.0f});
        regen = system.register_effect(std::move(regen_def));

        EffectDefinition focus_def;
        focus_def.name = "Buff.FireFocus";
        focus_def.duration = EffectDuration::Duration;
        focus_def.duration_ticks = 10;
        focus_def.modifiers.push_back(AttributeModifier{health, ModifierOp::Add, 10.0f});
        focus = system.register_effect(std::move(focus_def));

        const TagId ability_dash = system.tag("Ability.Dash");
        const TagId ability_fire = system.tag("Ability.Fire");

        AbilityDefinition dash_def;
        dash_def.name = "Dash";
        dash_def.ability_tags = make_tags({ability_dash});
        dash_def.activation_required_tags = make_tags({grounded});
        dash_def.activation_blocked_tags = make_tags({stunned});
        dash_def.activation_owned_tags = make_tags({dashing});
        dash_def.cooldown_ticks = 30;
        dash_def.duration_ticks = 15;
        const AbilityId dash_id = system.register_ability(std::move(dash_def));
        dash = system.grant_ability(dash_id);

        AbilityDefinition fire_def;
        fire_def.name = "Fire";
        fire_def.ability_tags = make_tags({ability_fire});
        fire_def.activation_required_tags = make_tags({armed});
        fire_def.activation_blocked_tags = make_tags({stunned});
        fire_def.activation_owned_tags = make_tags({casting});
        fire_def.cooldown_ticks = 20;
        fire_def.duration_ticks = 10;
        fire_def.costs.push_back(AbilityCost{mana, 10.0f});
        fire_def.effects_on_activate.push_back(focus);
        const AbilityId fire_id = system.register_ability(std::move(fire_def));
        fire = system.grant_ability(fire_id);
    }
};

} // namespace

TEST_CASE(ability_tags_hierarchy_and_counts) {
    AbilitySystem system;
    const TagId root = system.tag("Ability");
    const TagId fire = system.tag("Ability.Fire");
    const TagId fireball = system.tag("Ability.Fire.Fireball");
    const TagId ice = system.tag("Ability.Ice");
    REQUIRE(root != kInvalidTag);
    REQUIRE(fire != kInvalidTag);
    REQUIRE(fireball != kInvalidTag);
    REQUIRE(ice != kInvalidTag);
    CHECK(system.tag("Ability.Fire") == fire);
    CHECK(system.tags().parent(fireball) == fire);
    CHECK(system.tags().parent(fire) == root);
    CHECK(system.tags().name(fireball) == "Ability.Fire.Fireball");

    CHECK(system.tags().matches(fireball, fire));
    CHECK(system.tags().matches(fireball, root));
    CHECK(system.tags().matches(fire, fire));
    CHECK(!system.tags().matches(fire, fireball));
    CHECK(!system.tags().matches(ice, fire));

    TagContainer owned;
    owned.add(fireball);
    owned.add(fireball);
    CHECK(owned.count(fireball) == 2u);
    CHECK(owned.has(fire, system.tags()));
    CHECK(owned.has(root, system.tags()));
    CHECK(owned.has_exact(fireball));
    CHECK(!owned.has_exact(fire));

    CHECK(!owned.remove(fireball));
    CHECK(owned.count(fireball) == 1u);
    CHECK(owned.remove(fireball));
    CHECK(owned.empty());

    const TagContainer required = make_tags({root, fire});
    owned.add(fireball);
    CHECK(owned.has_all(required, system.tags()));
    const TagContainer any = make_tags({ice, fire});
    CHECK(owned.has_any(any, system.tags()));

    // Unknown tags never match, even against the invalid id.
    CHECK(!owned.has(kInvalidTag, system.tags()));
    CHECK(!system.has_owned_tag(ice));
}

TEST_CASE(attribute_modifier_aggregation_and_clamping) {
    AttributeSet attributes;
    const AttributeId value = attributes.register_attribute("Value", 100.0f, 0.0f, 200.0f);
    REQUIRE(value != kInvalidAttribute);
    CHECK(attributes.base(value) == 100.0f);
    CHECK(attributes.current(value) == 100.0f);

    std::vector<AttributeModifier> modifiers = {
        {value, ModifierOp::Add, 20.0f},
        {value, ModifierOp::Add, -10.0f},
        {value, ModifierOp::Multiply, 1.5f},
        {value, ModifierOp::Multiply, 2.0f},
    };
    attributes.recompute(modifiers);
    // (100 + 10) * (1.5 * 2) = 330, clamped to the range.
    CHECK(attributes.current(value) == 200.0f);
    CHECK(attributes.base(value) == 100.0f);

    modifiers.push_back({value, ModifierOp::Override, 42.0f});
    attributes.recompute(modifiers);
    CHECK(attributes.current(value) == 42.0f);

    attributes.adjust_base(value, 500.0f);
    CHECK(attributes.base(value) == 200.0f);
    attributes.adjust_base(value, -250.0f);
    CHECK(attributes.base(value) == 0.0f);

    // Non-finite input is ignored rather than poisoning the state hash.
    attributes.adjust_base(value, std::nanf(""));
    CHECK(attributes.base(value) == 0.0f);
}

TEST_CASE(effect_duration_applies_and_expires_exactly) {
    Fixture fixture;
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);

    const EffectHandle handle = fixture.system.apply_effect(fixture.buff);
    REQUIRE(handle != kInvalidEffectHandle);
    CHECK(fixture.system.attribute_current(fixture.health) == 110.0f);
    REQUIRE(fixture.system.active_effects().size() == 1u);
    CHECK(fixture.system.active_effects()[0].remaining_ticks == 20u);

    fixture.system.tick(19);
    CHECK(fixture.system.attribute_current(fixture.health) == 110.0f);
    CHECK(fixture.system.has_effect(handle));

    fixture.system.tick();
    CHECK(!fixture.system.has_effect(handle));
    CHECK(fixture.system.active_effects().empty());
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);

    // Removing an effect also restores the derived value.
    const EffectHandle second = fixture.system.apply_effect(fixture.buff);
    CHECK(fixture.system.attribute_current(fixture.health) == 110.0f);
    CHECK(fixture.system.remove_effect(second));
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);
    CHECK(!fixture.system.remove_effect(second));
}

TEST_CASE(periodic_effect_ticks_on_period_and_grants_tags) {
    Fixture fixture;
    const EffectHandle handle = fixture.system.apply_effect(fixture.burn);
    REQUIRE(handle != kInvalidEffectHandle);
    CHECK(fixture.system.has_owned_tag(fixture.burning));
    // execute_on_apply: the first tick lands immediately.
    CHECK(fixture.system.attribute_current(fixture.health) == 95.0f);

    fixture.system.tick(10);
    CHECK(fixture.system.attribute_current(fixture.health) == 90.0f);
    fixture.system.tick(10);
    CHECK(fixture.system.attribute_current(fixture.health) == 85.0f);
    fixture.system.tick(10);
    CHECK(fixture.system.attribute_current(fixture.health) == 80.0f);
    CHECK(!fixture.system.has_effect(handle));
    CHECK(!fixture.system.has_owned_tag(fixture.burning));

    fixture.system.tick(30);
    CHECK(fixture.system.attribute_current(fixture.health) == 80.0f);
}

TEST_CASE(effect_stacks_cap_and_refresh_duration) {
    Fixture fixture;
    const EffectHandle first = fixture.system.apply_effect(fixture.regen, 2);
    REQUIRE(first != kInvalidEffectHandle);
    CHECK(fixture.system.effect_stacks(fixture.regen) == 2u);
    CHECK(fixture.system.attribute_current(fixture.health) == 104.0f);

    const EffectHandle second = fixture.system.apply_effect(fixture.regen);
    CHECK(second == first);
    CHECK(fixture.system.effect_stacks(fixture.regen) == 3u);
    CHECK(fixture.system.attribute_current(fixture.health) == 106.0f);

    fixture.system.tick(10);
    const EffectHandle capped = fixture.system.apply_effect(fixture.regen);
    CHECK(capped == first);
    CHECK(fixture.system.effect_stacks(fixture.regen) == 3u);
    CHECK(fixture.system.attribute_current(fixture.health) == 106.0f);
    CHECK(fixture.system.active_effects()[0].remaining_ticks == 20u);

    fixture.system.tick(20);
    CHECK(fixture.system.active_effects().empty());
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);
}

TEST_CASE(ability_tag_gating_required_blocked_and_silence) {
    Fixture fixture;
    ActivationResult result = fixture.system.can_activate(fixture.dash);
    CHECK(!result.ok);
    CHECK(result.failure == ActivationFailure::MissingRequiredTags);
    REQUIRE(result.failing_tags.size() == 1u);
    CHECK(result.failing_tags[0] == fixture.grounded);

    fixture.system.add_owned_tag(fixture.grounded);
    CHECK(fixture.system.can_activate(fixture.dash).ok);

    fixture.system.add_owned_tag(fixture.stunned);
    result = fixture.system.can_activate(fixture.dash);
    CHECK(!result.ok);
    CHECK(result.failure == ActivationFailure::BlockedTags);
    REQUIRE(result.failing_tags.size() == 1u);
    CHECK(result.failing_tags[0] == fixture.stunned);

    fixture.system.remove_owned_tag(fixture.stunned);
    CHECK(fixture.system.can_activate(fixture.dash).ok);

    // A system-wide silence tag blocks by the ability's identity tags.
    fixture.system.add_blocked_ability_tag(fixture.system.tag("Ability"));
    result = fixture.system.can_activate(fixture.dash);
    CHECK(!result.ok);
    CHECK(result.failure == ActivationFailure::BlockedAbilityTag);
    fixture.system.remove_blocked_ability_tag(fixture.system.tag("Ability"));
    CHECK(fixture.system.can_activate(fixture.dash).ok);
}

TEST_CASE(ability_cost_cooldown_and_activation_window) {
    Fixture fixture;
    fixture.system.add_owned_tag(fixture.armed);
    CHECK(fixture.system.ticks_for_seconds(0.5f) == 30u);
    CHECK(fixture.system.ticks_for_seconds(0.0f) == 0u);
    CHECK(fixture.system.ticks_for_seconds(0.001f) == 1u);

    ActivationResult result = fixture.system.try_activate(fixture.fire);
    REQUIRE(result.ok);
    CHECK(fixture.system.attribute_current(fixture.mana) == 40.0f);
    CHECK(fixture.system.is_ability_active(fixture.fire));
    CHECK(fixture.system.has_owned_tag(fixture.casting));
    CHECK(fixture.system.cooldown_remaining(fixture.fire) == 20u);

    // Still active: the active gate is reported before the cooldown gate.
    result = fixture.system.try_activate(fixture.fire);
    CHECK(!result.ok);
    CHECK(result.failure == ActivationFailure::AlreadyActive);

    fixture.system.tick(10);
    CHECK(!fixture.system.is_ability_active(fixture.fire));
    CHECK(!fixture.system.has_owned_tag(fixture.casting));
    CHECK(fixture.system.cooldown_remaining(fixture.fire) == 10u);
    result = fixture.system.try_activate(fixture.fire);
    CHECK(!result.ok);
    CHECK(result.failure == ActivationFailure::Cooldown);

    fixture.system.tick(10);
    CHECK(fixture.system.cooldown_remaining(fixture.fire) == 0u);
    CHECK(fixture.system.can_activate(fixture.fire).ok);

    fixture.system.set_attribute_base(fixture.mana, 5.0f);
    result = fixture.system.can_activate(fixture.fire);
    CHECK(!result.ok);
    CHECK(result.failure == ActivationFailure::InsufficientCost);

    CHECK(!fixture.system.can_activate(kInvalidAbilityHandle).ok);
    CHECK(fixture.system.can_activate(kInvalidAbilityHandle).failure == ActivationFailure::InvalidHandle);
}

TEST_CASE(ability_cancel_removes_owned_tags_but_keeps_cooldown) {
    Fixture fixture;
    fixture.system.add_owned_tag(fixture.grounded);
    REQUIRE(fixture.system.try_activate(fixture.dash).ok);
    CHECK(fixture.system.has_owned_tag(fixture.dashing));
    CHECK(fixture.system.cooldown_remaining(fixture.dash) == 30u);

    fixture.system.tick(5);
    CHECK(fixture.system.cooldown_remaining(fixture.dash) == 25u);
    CHECK(fixture.system.is_ability_active(fixture.dash));

    fixture.system.clear_events();
    REQUIRE(fixture.system.cancel_ability(fixture.dash));
    CHECK(!fixture.system.is_ability_active(fixture.dash));
    CHECK(!fixture.system.has_owned_tag(fixture.dashing));
    CHECK(fixture.system.cooldown_remaining(fixture.dash) == 25u);
    CHECK(has_event(fixture.system.events(), AbilityEventType::AbilityCancelled));
    CHECK(!fixture.system.cancel_ability(fixture.dash));

    // Natural end emits AbilityEnded and leaves the cooldown ticking.
    Fixture other;
    other.system.add_owned_tag(other.grounded);
    REQUIRE(other.system.try_activate(other.dash).ok);
    other.system.clear_events();
    other.system.tick(15);
    CHECK(!other.system.is_ability_active(other.dash));
    CHECK(!other.system.has_owned_tag(other.dashing));
    CHECK(other.system.cooldown_remaining(other.dash) == 15u);
    CHECK(has_event(other.system.events(), AbilityEventType::AbilityEnded));

    other.system.tick(15);
    CHECK(other.system.cooldown_remaining(other.dash) == 0u);
}

TEST_CASE(ability_event_order_for_fire_activation) {
    Fixture fixture;
    fixture.system.add_owned_tag(fixture.armed);
    fixture.system.clear_events();
    REQUIRE(fixture.system.try_activate(fixture.fire).ok);
    REQUIRE(fixture.system.events().size() == 2u);
    CHECK(fixture.system.events()[0].type == AbilityEventType::AbilityActivated);
    CHECK(fixture.system.events()[0].ability == fixture.fire);
    CHECK(fixture.system.events()[1].type == AbilityEventType::EffectApplied);
    CHECK(fixture.system.events()[1].effect_id == fixture.focus);

    fixture.system.tick(10);
    const std::vector<AbilityEvent> events = fixture.system.consume_events();
    CHECK(has_event(events, AbilityEventType::AbilityEnded));
    CHECK(has_event(events, AbilityEventType::EffectRemoved));
    CHECK(fixture.system.events().empty());
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);
}

TEST_CASE(ability_replay_is_deterministic_lockstep) {
    Fixture left;
    Fixture right;

    for (u64 tick = 0; tick < 180; ++tick) {
        if (tick == 0) {
            left.system.add_owned_tag(left.grounded);
            left.system.add_owned_tag(left.armed);
            right.system.add_owned_tag(right.grounded);
            right.system.add_owned_tag(right.armed);
        } else if (tick == 5) {
            CHECK(left.system.try_activate(left.dash).ok);
            CHECK(right.system.try_activate(right.dash).ok);
        } else if (tick == 20) {
            CHECK(left.system.try_activate(left.fire).ok);
            CHECK(right.system.try_activate(right.fire).ok);
        } else if (tick == 30) {
            left.system.add_owned_tag(left.stunned);
            right.system.add_owned_tag(right.stunned);
        } else if (tick == 31) {
            CHECK(!left.system.try_activate(left.fire).ok);
            CHECK(!right.system.try_activate(right.fire).ok);
        } else if (tick == 40) {
            left.system.remove_owned_tag(left.stunned);
            right.system.remove_owned_tag(right.stunned);
        }
        left.system.tick();
        right.system.tick();
        CHECK(left.system.state_hash() == right.system.state_hash());
    }

    CHECK(left.system.attribute_current(left.health) == right.system.attribute_current(right.health));
    CHECK(left.system.attribute_current(left.mana) == right.system.attribute_current(right.mana));
    CHECK(left.system.events().size() == right.system.events().size());
    CHECK(left.system.granted_abilities().size() == 2u);
    CHECK(left.system.active_effects().size() == right.system.active_effects().size());
}

TEST_CASE(fixed_step_tick_chunking_is_equivalent) {
    Fixture single;
    Fixture chunked;
    single.system.add_owned_tag(single.grounded);
    chunked.system.add_owned_tag(chunked.grounded);
    REQUIRE(single.system.try_activate(single.dash).ok);
    REQUIRE(chunked.system.try_activate(chunked.dash).ok);
    REQUIRE(single.system.apply_effect(single.burn) != kInvalidEffectHandle);
    REQUIRE(chunked.system.apply_effect(chunked.burn) != kInvalidEffectHandle);

    single.system.tick(47);
    chunked.system.tick(17);
    chunked.system.tick(30);
    CHECK(single.system.state_hash() == chunked.system.state_hash());
    CHECK(single.system.attribute_current(single.health) == chunked.system.attribute_current(chunked.health));
    CHECK(single.system.cooldown_remaining(single.dash) == 0u);
}

TEST_CASE(prediction_reject_restores_exact_state) {
    Fixture fixture(false);
    fixture.system.add_owned_tag(fixture.armed);

    const u64 before = fixture.system.state_hash();
    const PredictionKey key = fixture.system.new_prediction_key();
    REQUIRE(key != kInvalidPredictionKey);
    REQUIRE(fixture.system.try_activate(fixture.fire, key).ok);

    CHECK(fixture.system.is_predicting(key));
    CHECK(fixture.system.pending_prediction_count() == 1u);
    CHECK(fixture.system.attribute_current(fixture.mana) == 40.0f);
    CHECK(fixture.system.attribute_current(fixture.health) == 110.0f);
    CHECK(fixture.system.cooldown_remaining(fixture.fire) == 20u);
    CHECK(fixture.system.is_ability_active(fixture.fire));
    CHECK(fixture.system.has_owned_tag(fixture.casting));
    CHECK(fixture.system.active_effects().size() == 1u);
    CHECK(fixture.system.state_hash() != before);

    REQUIRE(fixture.system.reject_prediction(key));
    CHECK(!fixture.system.is_predicting(key));
    CHECK(fixture.system.pending_prediction_count() == 0u);
    CHECK(fixture.system.rejected_prediction_count() == 1u);
    CHECK(fixture.system.state_hash() == before);
    CHECK(fixture.system.attribute_current(fixture.mana) == 50.0f);
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);
    CHECK(fixture.system.cooldown_remaining(fixture.fire) == 0u);
    CHECK(!fixture.system.is_ability_active(fixture.fire));
    CHECK(!fixture.system.has_owned_tag(fixture.casting));
    CHECK(fixture.system.active_effects().empty());

    const std::vector<AbilityEvent> events = fixture.system.consume_events();
    CHECK(has_event(events, AbilityEventType::AbilityCancelled, key));
    CHECK(has_event(events, AbilityEventType::EffectRemoved, key));
    CHECK(!fixture.system.reject_prediction(key));
}

TEST_CASE(prediction_confirm_keeps_predicted_state) {
    Fixture fixture(false);
    fixture.system.add_owned_tag(fixture.armed);
    const PredictionKey key = fixture.system.new_prediction_key();
    REQUIRE(fixture.system.try_activate(fixture.fire, key).ok);
    const u64 predicted = fixture.system.state_hash();

    REQUIRE(fixture.system.confirm_prediction(key));
    CHECK(!fixture.system.confirm_prediction(key));
    CHECK(fixture.system.pending_prediction_count() == 0u);
    CHECK(fixture.system.state_hash() == predicted);
    CHECK(fixture.system.attribute_current(fixture.mana) == 40.0f);

    fixture.system.tick(10);
    CHECK(fixture.system.cooldown_remaining(fixture.fire) == 10u);
    CHECK(!fixture.system.is_ability_active(fixture.fire));
    CHECK(fixture.system.attribute_current(fixture.health) == 100.0f);

    // Authoritative owners ignore prediction keys: no rollback record exists.
    Fixture server(true);
    server.system.add_owned_tag(server.armed);
    const PredictionKey server_key = server.system.new_prediction_key();
    REQUIRE(server.system.try_activate(server.fire, server_key).ok);
    CHECK(!server.system.is_predicting(server_key));
    CHECK(server.system.pending_prediction_count() == 0u);
}
