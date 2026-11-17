#include "whale/game/ability/AbilitySystem.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace whale::game::ability {
namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;
constexpr f32 kCostEpsilon = 1.0e-4f;

u64 mix(u64 hash, u64 value) {
    hash ^= value;
    hash *= kFnvPrime;
    return hash;
}

f32 scaled_magnitude(ModifierOp op, f32 magnitude, u32 stacks) {
    if (op != ModifierOp::Multiply) {
        return magnitude * static_cast<f32>(stacks);
    }
    f32 result = 1.0f;
    for (u32 index = 0; index < stacks; ++index) {
        result *= magnitude;
    }
    return result;
}

} // namespace

AbilitySystem::AbilitySystem(u32 fixed_rate) {
    set_fixed_rate(fixed_rate);
}

void AbilitySystem::set_fixed_rate(u32 fixed_rate) {
    fixed_rate_ = fixed_rate == 0 ? 1 : fixed_rate;
}

f32 AbilitySystem::fixed_delta() const {
    return 1.0f / static_cast<f32>(fixed_rate_);
}

u32 AbilitySystem::ticks_for_seconds(f32 seconds) const {
    if (!(seconds > 0.0f) || !std::isfinite(seconds)) {
        return 0;
    }
    const f64 ticks = std::ceil(static_cast<f64>(seconds) * static_cast<f64>(fixed_rate_));
    if (ticks >= static_cast<f64>(0xFFFFFFFFu)) {
        return 0xFFFFFFFFu;
    }
    return static_cast<u32>(std::max<f64>(ticks, 1.0));
}

// -- Tags -----------------------------------------------------------------

TagId AbilitySystem::tag(std::string_view name) {
    return tags_.register_tag(name);
}

TagId AbilitySystem::find_tag(std::string_view name) const {
    return tags_.find_tag(name);
}

void AbilitySystem::add_owned_tag(TagId tag) {
    owned_tags_.add(tag);
}

bool AbilitySystem::remove_owned_tag(TagId tag) {
    if (owned_tags_.count(tag) == 0) {
        return false;
    }
    owned_tags_.remove(tag);
    return true;
}

bool AbilitySystem::has_owned_tag(TagId query) const {
    return owned_tags_.has(query, tags_);
}

bool AbilitySystem::has_owned_tag(std::string_view name) const {
    return has_owned_tag(tags_.find_tag(name));
}

void AbilitySystem::add_blocked_ability_tag(TagId tag) {
    blocked_ability_tags_.add(tag);
}

bool AbilitySystem::remove_blocked_ability_tag(TagId tag) {
    if (blocked_ability_tags_.count(tag) == 0) {
        return false;
    }
    blocked_ability_tags_.remove(tag);
    return true;
}

bool AbilitySystem::is_ability_tag_blocked(AbilityId ability) const {
    const AbilityDefinition* definition = ability_definition(ability);
    if (definition == nullptr || blocked_ability_tags_.empty()) {
        return false;
    }
    // A blocked tag silences abilities whose identity tag descends from it:
    // blocked "Ability" matches an ability tagged "Ability.Dash".
    for (const auto& [blocked_tag, blocked_count] : blocked_ability_tags_.entries()) {
        (void)blocked_count;
        for (const auto& [ability_tag, ability_count] : definition->ability_tags.entries()) {
            (void)ability_count;
            if (tags_.matches(ability_tag, blocked_tag)) {
                return true;
            }
        }
    }
    return false;
}

// -- Attributes -----------------------------------------------------------

AttributeId AbilitySystem::register_attribute(std::string_view name, f32 base, f32 min, f32 max) {
    return attributes_.register_attribute(name, base, min, max);
}

AttributeId AbilitySystem::find_attribute(std::string_view name) const {
    return attributes_.find_attribute(name);
}

f32 AbilitySystem::attribute_base(AttributeId attribute) const {
    return attributes_.base(attribute);
}

f32 AbilitySystem::attribute_current(AttributeId attribute) const {
    return attributes_.current(attribute);
}

void AbilitySystem::set_attribute_base(AttributeId attribute, f32 value) {
    attributes_.set_base(attribute, value);
    recompute_attributes();
}

void AbilitySystem::adjust_attribute(AttributeId attribute, f32 delta) {
    attributes_.adjust_base(attribute, delta);
    recompute_attributes();
}

// -- Abilities ------------------------------------------------------------

AbilityId AbilitySystem::register_ability(AbilityDefinition definition) {
    if (!definition.name.empty()) {
        if (const auto it = ability_lookup_.find(definition.name); it != ability_lookup_.end()) {
            return it->second;
        }
    }
    abilities_.push_back(std::move(definition));
    const AbilityId id = static_cast<AbilityId>(abilities_.size());
    if (!abilities_.back().name.empty()) {
        ability_lookup_.emplace(abilities_.back().name, id);
    }
    return id;
}

AbilityId AbilitySystem::find_ability(std::string_view name) const {
    const auto it = ability_lookup_.find(std::string(name));
    return it == ability_lookup_.end() ? kInvalidAbility : it->second;
}

const AbilityDefinition* AbilitySystem::ability_definition(AbilityId ability) const {
    if (ability == kInvalidAbility || static_cast<usize>(ability) > abilities_.size()) {
        return nullptr;
    }
    return &abilities_[ability - 1];
}

AbilityHandle AbilitySystem::grant_ability(AbilityId ability) {
    if (ability_definition(ability) == nullptr) {
        return kInvalidAbilityHandle;
    }
    const AbilityHandle handle = next_ability_handle_++;
    granted_abilities_.push_back(GrantedAbility{handle, ability});
    return handle;
}

bool AbilitySystem::revoke_ability(AbilityHandle handle) {
    const auto granted_it =
        std::find_if(granted_abilities_.begin(), granted_abilities_.end(),
                     [&](const GrantedAbility& granted) { return granted.handle == handle; });
    if (granted_it == granted_abilities_.end()) {
        return false;
    }
    if (ActiveAbilityState* active = find_active_ability(handle); active != nullptr) {
        const usize index = static_cast<usize>(active - active_abilities_.data());
        end_ability_at(index, true);
    }
    const auto refreshed =
        std::find_if(granted_abilities_.begin(), granted_abilities_.end(),
                     [&](const GrantedAbility& granted) { return granted.handle == handle; });
    if (refreshed != granted_abilities_.end()) {
        granted_abilities_.erase(refreshed);
    }
    return true;
}

bool AbilitySystem::has_ability(AbilityHandle handle) const {
    return find_granted(handle) != nullptr;
}

std::vector<GrantedAbilityInfo> AbilitySystem::granted_abilities() const {
    std::vector<GrantedAbilityInfo> result;
    result.reserve(granted_abilities_.size());
    for (const GrantedAbility& granted : granted_abilities_) {
        result.push_back(GrantedAbilityInfo{granted.handle, granted.definition});
    }
    return result;
}

const AbilitySystem::GrantedAbility* AbilitySystem::find_granted(AbilityHandle handle) const {
    const auto it = std::find_if(granted_abilities_.begin(), granted_abilities_.end(),
                                 [&](const GrantedAbility& granted) { return granted.handle == handle; });
    return it == granted_abilities_.end() ? nullptr : &*it;
}

AbilitySystem::ActiveAbilityState* AbilitySystem::find_active_ability(AbilityHandle handle) {
    const auto it = std::find_if(active_abilities_.begin(), active_abilities_.end(),
                                 [&](const ActiveAbilityState& active) { return active.handle == handle; });
    return it == active_abilities_.end() ? nullptr : &*it;
}

const AbilitySystem::ActiveAbilityState* AbilitySystem::find_active_ability(AbilityHandle handle) const {
    const auto it = std::find_if(active_abilities_.begin(), active_abilities_.end(),
                                 [&](const ActiveAbilityState& active) { return active.handle == handle; });
    return it == active_abilities_.end() ? nullptr : &*it;
}

AbilitySystem::CooldownState* AbilitySystem::find_cooldown(AbilityId ability) {
    const auto it = std::find_if(cooldowns_.begin(), cooldowns_.end(), [&](const CooldownState& cooldown) {
        return cooldown.definition == ability;
    });
    return it == cooldowns_.end() ? nullptr : &*it;
}

const AbilitySystem::CooldownState* AbilitySystem::find_cooldown(AbilityId ability) const {
    const auto it = std::find_if(cooldowns_.begin(), cooldowns_.end(), [&](const CooldownState& cooldown) {
        return cooldown.definition == ability;
    });
    return it == cooldowns_.end() ? nullptr : &*it;
}

ActivationResult AbilitySystem::can_activate(AbilityHandle handle) const {
    ActivationResult result;
    const GrantedAbility* granted = find_granted(handle);
    if (granted == nullptr) {
        result.failure = ActivationFailure::InvalidHandle;
        return result;
    }
    const AbilityDefinition* definition = ability_definition(granted->definition);
    if (definition == nullptr) {
        result.failure = ActivationFailure::UnknownAbility;
        return result;
    }

    if (!definition->can_retrigger && find_active_ability(handle) != nullptr) {
        result.failure = ActivationFailure::AlreadyActive;
        return result;
    }
    if (cooldown_remaining(granted->definition) > 0) {
        result.failure = ActivationFailure::Cooldown;
        return result;
    }
    if (is_ability_tag_blocked(granted->definition)) {
        result.failure = ActivationFailure::BlockedAbilityTag;
        return result;
    }

    for (const auto& [tag, count] : definition->activation_blocked_tags.entries()) {
        (void)count;
        if (owned_tags_.has(tag, tags_)) {
            result.failing_tags.push_back(tag);
        }
    }
    if (!result.failing_tags.empty()) {
        result.failure = ActivationFailure::BlockedTags;
        return result;
    }

    for (const auto& [tag, count] : definition->activation_required_tags.entries()) {
        (void)count;
        if (!owned_tags_.has(tag, tags_)) {
            result.failing_tags.push_back(tag);
        }
    }
    if (!result.failing_tags.empty()) {
        result.failure = ActivationFailure::MissingRequiredTags;
        return result;
    }

    for (const AbilityCost& cost : definition->costs) {
        if (!attributes_.is_valid(cost.attribute) || cost.amount < 0.0f ||
            attributes_.current(cost.attribute) + kCostEpsilon < cost.amount) {
            result.failure = ActivationFailure::InsufficientCost;
            return result;
        }
    }

    result.ok = true;
    return result;
}

ActivationResult AbilitySystem::try_activate(AbilityHandle handle, PredictionKey prediction_key) {
    ActivationResult result = can_activate(handle);
    if (!result.ok) {
        return result;
    }

    const GrantedAbility* granted = find_granted(handle);
    const AbilityDefinition* definition = ability_definition(granted->definition);

    begin_prediction_scope(prediction_key);

    for (const AbilityCost& cost : definition->costs) {
        attributes_.adjust_base(cost.attribute, -cost.amount);
    }
    start_cooldown(granted->definition);

    for (const auto& [tag, count] : definition->activation_owned_tags.entries()) {
        for (u32 index = 0; index < count; ++index) {
            owned_tags_.add(tag);
        }
    }
    recompute_attributes();

    push_event(AbilityEventType::AbilityActivated, handle, granted->definition, kInvalidEffectHandle,
               kInvalidEffect, 0, prediction_key);

    for (EffectId effect : definition->effects_on_activate) {
        apply_effect(effect, 1, prediction_key);
    }

    if (definition->duration_ticks == 0) {
        for (const auto& [tag, count] : definition->activation_owned_tags.entries()) {
            owned_tags_.remove_count(tag, count);
        }
        for (EffectId effect : definition->effects_on_end) {
            apply_effect(effect, 1, prediction_key);
        }
        push_event(AbilityEventType::AbilityEnded, handle, granted->definition, kInvalidEffectHandle,
                   kInvalidEffect, 0, prediction_key);
    } else {
        active_abilities_.push_back(
            ActiveAbilityState{handle, granted->definition, definition->duration_ticks});
    }

    recompute_attributes();
    note_predicted_ability(prediction_key, handle, granted->definition);
    return result;
}

void AbilitySystem::start_cooldown(AbilityId ability) {
    const AbilityDefinition* definition = ability_definition(ability);
    if (definition == nullptr || definition->cooldown_ticks == 0) {
        return;
    }
    if (CooldownState* cooldown = find_cooldown(ability); cooldown != nullptr) {
        cooldown->remaining_ticks = std::max(cooldown->remaining_ticks, definition->cooldown_ticks);
        return;
    }
    cooldowns_.push_back(CooldownState{ability, definition->cooldown_ticks});
}

bool AbilitySystem::cancel_ability(AbilityHandle handle) {
    ActiveAbilityState* active = find_active_ability(handle);
    if (active == nullptr) {
        return false;
    }
    const AbilityDefinition* definition = ability_definition(active->definition);
    if (definition != nullptr && !definition->can_be_cancelled) {
        return false;
    }
    const usize index = static_cast<usize>(active - active_abilities_.data());
    end_ability_at(index, true);
    return true;
}

void AbilitySystem::end_ability_at(usize index, bool cancelled) {
    const AbilityHandle handle = active_abilities_[index].handle;
    const AbilityId ability = active_abilities_[index].definition;
    const AbilityDefinition* definition = ability_definition(ability);
    active_abilities_.erase(active_abilities_.begin() + static_cast<isize>(index));

    if (definition != nullptr) {
        for (const auto& [tag, count] : definition->activation_owned_tags.entries()) {
            owned_tags_.remove_count(tag, count);
        }
        for (EffectId effect : definition->effects_on_end) {
            apply_effect(effect, 1, kInvalidPredictionKey);
        }
    }

    push_event(cancelled ? AbilityEventType::AbilityCancelled : AbilityEventType::AbilityEnded, handle,
               ability, kInvalidEffectHandle, kInvalidEffect, 0, kInvalidPredictionKey);
    recompute_attributes();
}

bool AbilitySystem::is_ability_active(AbilityHandle handle) const {
    return find_active_ability(handle) != nullptr;
}

u32 AbilitySystem::cooldown_remaining(AbilityHandle handle) const {
    const GrantedAbility* granted = find_granted(handle);
    return granted == nullptr ? 0u : cooldown_remaining(granted->definition);
}

u32 AbilitySystem::cooldown_remaining(AbilityId ability) const {
    const CooldownState* cooldown = find_cooldown(ability);
    return cooldown == nullptr ? 0u : cooldown->remaining_ticks;
}

// -- Effects --------------------------------------------------------------

EffectId AbilitySystem::register_effect(EffectDefinition definition) {
    if (!definition.name.empty()) {
        if (const auto it = effect_lookup_.find(definition.name); it != effect_lookup_.end()) {
            return it->second;
        }
    }
    effects_.push_back(std::move(definition));
    const EffectId id = static_cast<EffectId>(effects_.size());
    if (!effects_.back().name.empty()) {
        effect_lookup_.emplace(effects_.back().name, id);
    }
    return id;
}

EffectId AbilitySystem::find_effect(std::string_view name) const {
    const auto it = effect_lookup_.find(std::string(name));
    return it == effect_lookup_.end() ? kInvalidEffect : it->second;
}

const EffectDefinition* AbilitySystem::effect_definition(EffectId effect) const {
    if (effect == kInvalidEffect || static_cast<usize>(effect) > effects_.size()) {
        return nullptr;
    }
    return &effects_[effect - 1];
}

void AbilitySystem::apply_base_modifiers(const std::vector<AttributeModifier>& modifiers, u32 stacks) {
    for (const AttributeModifier& modifier : modifiers) {
        if (!attributes_.is_valid(modifier.attribute)) {
            continue;
        }
        const f32 magnitude = scaled_magnitude(modifier.op, modifier.magnitude, stacks);
        switch (modifier.op) {
        case ModifierOp::Add:
            attributes_.adjust_base(modifier.attribute, magnitude);
            break;
        case ModifierOp::Multiply:
            attributes_.set_base(modifier.attribute, attributes_.base(modifier.attribute) * magnitude);
            break;
        case ModifierOp::Override:
            attributes_.set_base(modifier.attribute, magnitude);
            break;
        }
    }
}

void AbilitySystem::execute_periodic(const EffectDefinition& definition, u32 stacks) {
    apply_base_modifiers(definition.periodic_modifiers, stacks);
    recompute_attributes();
}

EffectHandle AbilitySystem::apply_effect(EffectId effect, u32 stacks, PredictionKey prediction_key) {
    const EffectDefinition* definition = effect_definition(effect);
    if (definition == nullptr) {
        return kInvalidEffectHandle;
    }
    if (stacks == 0) {
        stacks = 1;
    }

    begin_prediction_scope(prediction_key);

    if (definition->duration == EffectDuration::Instant) {
        apply_base_modifiers(definition->modifiers, stacks);
        recompute_attributes();
        push_event(AbilityEventType::EffectApplied, kInvalidAbilityHandle, kInvalidAbility,
                   kInvalidEffectHandle, effect, stacks, prediction_key);
        return kInvalidEffectHandle;
    }

    // Re-applying an existing effect refreshes it; with max_stacks > 1 it also
    // adds stacks up to the cap. Predicted applications are noted per key.
    for (ActiveEffectState& active : active_effects_) {
        if (active.definition != effect) {
            continue;
        }
        const u32 max_stacks = std::max(1u, definition->max_stacks);
        u32 added = 0;
        if (max_stacks > 1 && active.stacks < max_stacks) {
            added = std::min(stacks, max_stacks - active.stacks);
            active.stacks += added;
            for (const auto& [tag, count] : definition->granted_tags.entries()) {
                for (u32 index = 0; index < count * added; ++index) {
                    owned_tags_.add(tag);
                }
            }
        }
        if (definition->refresh_duration_on_stack && definition->duration == EffectDuration::Duration) {
            active.remaining_ticks = definition->duration_ticks;
        }
        if (definition->reset_period_on_stack && definition->period_ticks > 0) {
            active.ticks_until_period = definition->period_ticks;
        }
        recompute_attributes();
        push_event(AbilityEventType::EffectApplied, kInvalidAbilityHandle, kInvalidAbility, active.handle,
                   effect, active.stacks, prediction_key);
        if (added > 0) {
            note_predicted_effect(prediction_key, active.handle, effect, active.stacks);
        }
        return active.handle;
    }

    const EffectHandle handle = next_effect_handle_++;
    ActiveEffectState state;
    state.handle = handle;
    state.definition = effect;
    state.stacks = stacks;
    state.remaining_ticks =
        definition->duration == EffectDuration::Duration ? definition->duration_ticks : 0u;
    state.ticks_until_period = definition->period_ticks;
    active_effects_.push_back(state);

    for (const auto& [tag, count] : definition->granted_tags.entries()) {
        for (u32 index = 0; index < count * stacks; ++index) {
            owned_tags_.add(tag);
        }
    }

    if (definition->period_ticks > 0 && definition->execute_on_apply) {
        execute_periodic(*definition, stacks);
    }
    recompute_attributes();

    push_event(AbilityEventType::EffectApplied, kInvalidAbilityHandle, kInvalidAbility, handle, effect,
               stacks, prediction_key);
    note_predicted_effect(prediction_key, handle, effect, stacks);
    return handle;
}

bool AbilitySystem::remove_effect(EffectHandle handle) {
    for (usize index = 0; index < active_effects_.size(); ++index) {
        if (active_effects_[index].handle == handle) {
            erase_effect_at(index);
            return true;
        }
    }
    return false;
}

void AbilitySystem::erase_effect_at(usize index) {
    const EffectHandle handle = active_effects_[index].handle;
    const EffectId effect = active_effects_[index].definition;
    const u32 stacks = active_effects_[index].stacks;
    const EffectDefinition* definition = effect_definition(effect);
    active_effects_.erase(active_effects_.begin() + static_cast<isize>(index));

    if (definition != nullptr) {
        for (const auto& [tag, count] : definition->granted_tags.entries()) {
            owned_tags_.remove_count(tag, count * stacks);
        }
    }
    push_event(AbilityEventType::EffectRemoved, kInvalidAbilityHandle, kInvalidAbility, handle, effect,
               stacks, kInvalidPredictionKey);
    recompute_attributes();
}

bool AbilitySystem::has_effect(EffectHandle handle) const {
    return std::any_of(active_effects_.begin(), active_effects_.end(),
                       [&](const ActiveEffectState& effect) { return effect.handle == handle; });
}

std::vector<ActiveEffectInfo> AbilitySystem::active_effects() const {
    std::vector<ActiveEffectInfo> result;
    result.reserve(active_effects_.size());
    for (const ActiveEffectState& effect : active_effects_) {
        result.push_back(ActiveEffectInfo{effect.handle, effect.definition, effect.stacks,
                                          effect.remaining_ticks, effect.ticks_until_period});
    }
    return result;
}

u32 AbilitySystem::effect_stacks(EffectId effect) const {
    u32 stacks = 0;
    for (const ActiveEffectState& active : active_effects_) {
        if (active.definition == effect) {
            stacks += active.stacks;
        }
    }
    return stacks;
}

void AbilitySystem::recompute_attributes() {
    std::vector<AttributeModifier> modifiers;
    for (const ActiveEffectState& active : active_effects_) {
        const EffectDefinition* definition = effect_definition(active.definition);
        if (definition == nullptr || definition->duration == EffectDuration::Instant) {
            continue;
        }
        for (const AttributeModifier& modifier : definition->modifiers) {
            AttributeModifier scaled = modifier;
            scaled.magnitude = scaled_magnitude(modifier.op, modifier.magnitude, active.stacks);
            modifiers.push_back(scaled);
        }
    }
    attributes_.recompute(modifiers);
}

// -- Simulation -----------------------------------------------------------

void AbilitySystem::tick() {
    ++tick_count_;

    for (usize index = 0; index < cooldowns_.size();) {
        if (cooldowns_[index].remaining_ticks > 0) {
            --cooldowns_[index].remaining_ticks;
        }
        if (cooldowns_[index].remaining_ticks == 0) {
            cooldowns_.erase(cooldowns_.begin() + static_cast<isize>(index));
        } else {
            ++index;
        }
    }

    for (usize index = 0; index < active_abilities_.size();) {
        if (active_abilities_[index].remaining_ticks > 0) {
            --active_abilities_[index].remaining_ticks;
        }
        if (active_abilities_[index].remaining_ticks == 0) {
            end_ability_at(index, false);
        } else {
            ++index;
        }
    }

    for (usize index = 0; index < active_effects_.size();) {
        ActiveEffectState& active = active_effects_[index];
        const EffectDefinition* definition = effect_definition(active.definition);
        if (definition == nullptr) {
            active_effects_.erase(active_effects_.begin() + static_cast<isize>(index));
            continue;
        }

        bool expired = false;
        if (definition->duration == EffectDuration::Duration) {
            if (active.remaining_ticks > 0) {
                --active.remaining_ticks;
            }
            expired = active.remaining_ticks == 0;
        }

        if (definition->period_ticks > 0) {
            if (active.ticks_until_period > 0) {
                --active.ticks_until_period;
            }
            if (active.ticks_until_period == 0) {
                execute_periodic(*definition, active.stacks);
                active.ticks_until_period = definition->period_ticks;
            }
        }

        if (expired) {
            erase_effect_at(index);
        } else {
            ++index;
        }
    }

    recompute_attributes();
}

void AbilitySystem::tick(u32 ticks) {
    for (u32 index = 0; index < ticks; ++index) {
        tick();
    }
}

// -- Events ---------------------------------------------------------------

void AbilitySystem::push_event(AbilityEventType type, AbilityHandle ability, AbilityId ability_id,
                               EffectHandle effect, EffectId effect_id, u32 stacks, PredictionKey key) {
    events_.push_back(AbilityEvent{type, tick_count_, ability, ability_id, effect, effect_id, stacks, key});
}

std::vector<AbilityEvent> AbilitySystem::consume_events() {
    std::vector<AbilityEvent> result = std::move(events_);
    events_.clear();
    return result;
}

// -- Prediction -----------------------------------------------------------

PredictionKey AbilitySystem::new_prediction_key() {
    return next_prediction_key_++;
}

bool AbilitySystem::is_predicting(PredictionKey key) const {
    return key != kInvalidPredictionKey && predictions_.find(key) != predictions_.end();
}

void AbilitySystem::begin_prediction_scope(PredictionKey key) {
    if (key == kInvalidPredictionKey || authoritative_ || is_predicting(key)) {
        return;
    }
    PredictionRecord record;
    record.key = key;
    record.before.attributes = attributes_;
    record.before.owned_tags = owned_tags_;
    record.before.granted_abilities = granted_abilities_;
    record.before.active_abilities = active_abilities_;
    record.before.active_effects = active_effects_;
    record.before.cooldowns = cooldowns_;
    record.before.next_ability_handle = next_ability_handle_;
    record.before.next_effect_handle = next_effect_handle_;
    predictions_.emplace(key, std::move(record));
}

void AbilitySystem::note_predicted_ability(PredictionKey key, AbilityHandle handle, AbilityId definition) {
    if (key == kInvalidPredictionKey || authoritative_) {
        return;
    }
    const auto it = predictions_.find(key);
    if (it == predictions_.end()) {
        return;
    }
    auto& abilities = it->second.activated_abilities;
    const bool known = std::any_of(abilities.begin(), abilities.end(),
                                   [&](const GrantedAbility& entry) { return entry.handle == handle; });
    if (!known) {
        abilities.push_back(GrantedAbility{handle, definition});
    }
}

void AbilitySystem::note_predicted_effect(PredictionKey key, EffectHandle handle, EffectId definition,
                                          u32 stacks) {
    if (key == kInvalidPredictionKey || authoritative_ || handle == kInvalidEffectHandle) {
        return;
    }
    const auto it = predictions_.find(key);
    if (it == predictions_.end()) {
        return;
    }
    auto& effects = it->second.applied_effects;
    const bool known = std::any_of(effects.begin(), effects.end(),
                                   [&](const PredictedEffect& entry) { return entry.handle == handle; });
    if (!known) {
        effects.push_back(PredictedEffect{handle, definition, stacks});
    }
}

bool AbilitySystem::confirm_prediction(PredictionKey key) {
    return predictions_.erase(key) > 0;
}

bool AbilitySystem::reject_prediction(PredictionKey key) {
    const auto it = predictions_.find(key);
    if (it == predictions_.end()) {
        return false;
    }
    PredictionRecord record = std::move(it->second);
    predictions_.erase(it);

    attributes_ = std::move(record.before.attributes);
    owned_tags_ = std::move(record.before.owned_tags);
    granted_abilities_ = std::move(record.before.granted_abilities);
    active_abilities_ = std::move(record.before.active_abilities);
    active_effects_ = std::move(record.before.active_effects);
    cooldowns_ = std::move(record.before.cooldowns);
    next_ability_handle_ = record.before.next_ability_handle;
    next_effect_handle_ = record.before.next_effect_handle;

    ++rejected_predictions_;
    // The restored state no longer contains the predicted activations or
    // effects, so emit the removal events gameplay code expects.
    for (const GrantedAbility& ability : record.activated_abilities) {
        push_event(AbilityEventType::AbilityCancelled, ability.handle, ability.definition,
                   kInvalidEffectHandle, kInvalidEffect, 0, key);
    }
    for (const PredictedEffect& effect : record.applied_effects) {
        push_event(AbilityEventType::EffectRemoved, kInvalidAbilityHandle, kInvalidAbility, effect.handle,
                   effect.definition, effect.stacks, key);
    }
    return true;
}

// -- State ----------------------------------------------------------------

u64 AbilitySystem::state_hash() const {
    u64 value = kFnvOffset;
    value = mix(value, tick_count_);
    value = mix(value, attributes_.hash());
    value = mix(value, owned_tags_.hash());
    value = mix(value, granted_abilities_.size());
    for (const GrantedAbility& granted : granted_abilities_) {
        value = mix(value, granted.handle);
        value = mix(value, granted.definition);
    }
    value = mix(value, active_abilities_.size());
    for (const ActiveAbilityState& active : active_abilities_) {
        value = mix(value, active.handle);
        value = mix(value, active.definition);
        value = mix(value, active.remaining_ticks);
    }
    value = mix(value, active_effects_.size());
    for (const ActiveEffectState& effect : active_effects_) {
        value = mix(value, effect.handle);
        value = mix(value, effect.definition);
        value = mix(value, effect.stacks);
        value = mix(value, effect.remaining_ticks);
        value = mix(value, effect.ticks_until_period);
    }
    value = mix(value, cooldowns_.size());
    for (const CooldownState& cooldown : cooldowns_) {
        value = mix(value, cooldown.definition);
        value = mix(value, cooldown.remaining_ticks);
    }
    value = mix(value, next_ability_handle_);
    value = mix(value, next_effect_handle_);
    return value;
}

} // namespace whale::game::ability
