#pragma once

#include "whale/core/Config.h"
#include "whale/game/ability/AbilityAttributes.h"
#include "whale/game/ability/AbilityEffects.h"
#include "whale/game/ability/AbilityTags.h"

#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::game::ability {

using AbilityId = u32;
using AbilityHandle = u64;
// A client-generated key that ties predicted side effects together so they can
// be confirmed (keep) or rejected (roll back) as one unit.
using PredictionKey = u64;

inline constexpr AbilityId kInvalidAbility = 0;
inline constexpr AbilityHandle kInvalidAbilityHandle = 0;
inline constexpr PredictionKey kInvalidPredictionKey = 0;

struct AbilityCost {
    AttributeId attribute = kInvalidAttribute;
    f32 amount = 0.0f;
};

// Ability authoring data. Tag requirements use hierarchical matching; the
// ability's own identity tags are only used for the system-wide "silence"
// check (add_blocked_ability_tag).
struct AbilityDefinition {
    std::string name;
    TagContainer ability_tags;
    TagContainer activation_required_tags;
    TagContainer activation_blocked_tags;
    TagContainer activation_owned_tags;
    u32 cooldown_ticks = 0;
    u32 duration_ticks = 0; // 0 ends immediately after activation
    bool can_be_cancelled = true;
    bool can_retrigger = false; // allows activation while already active
    std::vector<AbilityCost> costs;
    std::vector<EffectId> effects_on_activate;
    std::vector<EffectId> effects_on_end;
};

enum class ActivationFailure : u8 {
    None,
    InvalidHandle,
    UnknownAbility,
    AlreadyActive,
    Cooldown,
    MissingRequiredTags,
    BlockedTags,
    BlockedAbilityTag,
    InsufficientCost,
};

struct ActivationResult {
    bool ok = false;
    ActivationFailure failure = ActivationFailure::None;
    // Tags that caused a required/blocked failure, in definition order.
    std::vector<TagId> failing_tags;

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

enum class AbilityEventType : u8 {
    AbilityActivated,
    AbilityEnded,
    AbilityCancelled,
    EffectApplied,
    EffectRemoved,
};

struct AbilityEvent {
    AbilityEventType type = AbilityEventType::AbilityActivated;
    u64 tick = 0;
    AbilityHandle ability = kInvalidAbilityHandle;
    AbilityId ability_id = kInvalidAbility;
    EffectHandle effect = kInvalidEffectHandle;
    EffectId effect_id = kInvalidEffect;
    u32 stacks = 0;
    PredictionKey prediction_key = kInvalidPredictionKey;
};

struct GrantedAbilityInfo {
    AbilityHandle handle = kInvalidAbilityHandle;
    AbilityId definition = kInvalidAbility;
};

// Owner-scoped ability system: attribute set, owned tags, granted abilities,
// cooldowns, and active effects. All timing is integer ticks so a fixed-step
// simulation is deterministic. The owner drives tick() from its fixed-step
// loop; there is no wall-clock or frame-rate dependence in this class.
//
// Prediction is local rollback only: a non-authoritative owner can activate or
// apply effects under a prediction key, then confirm (keep) or reject (restore
// the exact pre-prediction simulation state). Networking is out of scope; N1
// supplies the transport that will carry PredictionKey values.
class AbilitySystem {
public:
    explicit AbilitySystem(u32 fixed_rate = 60);

    [[nodiscard]] u32 fixed_rate() const noexcept { return fixed_rate_; }
    void set_fixed_rate(u32 fixed_rate);
    [[nodiscard]] f32 fixed_delta() const;
    // Converts seconds to a tick count at the configured rate. Positive
    // durations round up so a nonzero duration never becomes zero ticks.
    [[nodiscard]] u32 ticks_for_seconds(f32 seconds) const;

    // -- Tags -------------------------------------------------------------
    TagId tag(std::string_view name);
    [[nodiscard]] TagId find_tag(std::string_view name) const;
    [[nodiscard]] const TagRegistry& tags() const noexcept { return tags_; }
    void add_owned_tag(TagId tag);
    bool remove_owned_tag(TagId tag);
    [[nodiscard]] bool has_owned_tag(TagId query) const;
    [[nodiscard]] bool has_owned_tag(std::string_view name) const;
    [[nodiscard]] const TagContainer& owned_tags() const noexcept { return owned_tags_; }
    void add_blocked_ability_tag(TagId tag);
    bool remove_blocked_ability_tag(TagId tag);
    [[nodiscard]] bool is_ability_tag_blocked(AbilityId ability) const;

    // -- Attributes -------------------------------------------------------
    AttributeId register_attribute(std::string_view name, f32 base = 0.0f,
                                   f32 min = std::numeric_limits<f32>::lowest(),
                                   f32 max = std::numeric_limits<f32>::max());
    [[nodiscard]] AttributeId find_attribute(std::string_view name) const;
    [[nodiscard]] const AttributeSet& attributes() const noexcept { return attributes_; }
    [[nodiscard]] f32 attribute_base(AttributeId attribute) const;
    [[nodiscard]] f32 attribute_current(AttributeId attribute) const;
    void set_attribute_base(AttributeId attribute, f32 value);
    void adjust_attribute(AttributeId attribute, f32 delta);

    // -- Abilities --------------------------------------------------------
    AbilityId register_ability(AbilityDefinition definition);
    [[nodiscard]] AbilityId find_ability(std::string_view name) const;
    [[nodiscard]] const AbilityDefinition* ability_definition(AbilityId ability) const;
    AbilityHandle grant_ability(AbilityId ability);
    bool revoke_ability(AbilityHandle handle);
    [[nodiscard]] bool has_ability(AbilityHandle handle) const;
    [[nodiscard]] std::vector<GrantedAbilityInfo> granted_abilities() const;

    // Side-effect free gate check. Failure order: handle/definition, already
    // active, cooldown, silence, blocked tags, required tags, cost.
    [[nodiscard]] ActivationResult can_activate(AbilityHandle handle) const;
    ActivationResult try_activate(AbilityHandle handle, PredictionKey prediction_key = kInvalidPredictionKey);
    bool cancel_ability(AbilityHandle handle);
    [[nodiscard]] bool is_ability_active(AbilityHandle handle) const;
    [[nodiscard]] usize active_ability_count() const noexcept { return active_abilities_.size(); }
    [[nodiscard]] u32 cooldown_remaining(AbilityHandle handle) const;
    [[nodiscard]] u32 cooldown_remaining(AbilityId ability) const;

    // -- Effects ----------------------------------------------------------
    EffectId register_effect(EffectDefinition definition);
    [[nodiscard]] EffectId find_effect(std::string_view name) const;
    [[nodiscard]] const EffectDefinition* effect_definition(EffectId effect) const;
    EffectHandle apply_effect(EffectId effect, u32 stacks = 1,
                              PredictionKey prediction_key = kInvalidPredictionKey);
    bool remove_effect(EffectHandle handle);
    [[nodiscard]] bool has_effect(EffectHandle handle) const;
    [[nodiscard]] std::vector<ActiveEffectInfo> active_effects() const;
    [[nodiscard]] u32 effect_stacks(EffectId effect) const;

    // -- Simulation -------------------------------------------------------
    // Advances exactly one fixed step: cooldowns, then active abilities (ending
    // those that reach zero), then active effects (periodic ticks and expiry).
    void tick();
    void tick(u32 ticks);
    [[nodiscard]] u64 tick_count() const noexcept { return tick_count_; }

    // -- Events -----------------------------------------------------------
    [[nodiscard]] const std::vector<AbilityEvent>& events() const noexcept { return events_; }
    [[nodiscard]] std::vector<AbilityEvent> consume_events();
    void clear_events() noexcept { events_.clear(); }

    // -- Prediction -------------------------------------------------------
    void set_authoritative(bool authoritative) noexcept { authoritative_ = authoritative; }
    [[nodiscard]] bool authoritative() const noexcept { return authoritative_; }
    // Deterministic counter-based keys: clients can log/replay them verbatim.
    PredictionKey new_prediction_key();
    [[nodiscard]] bool is_predicting(PredictionKey key) const;
    bool confirm_prediction(PredictionKey key);
    bool reject_prediction(PredictionKey key);
    [[nodiscard]] usize pending_prediction_count() const noexcept { return predictions_.size(); }
    [[nodiscard]] u64 rejected_prediction_count() const noexcept { return rejected_predictions_; }

    // Stable hash of all mutable simulation state. Two systems fed the same
    // commands produce the same hash at every tick.
    [[nodiscard]] u64 state_hash() const;

private:
    struct GrantedAbility {
        AbilityHandle handle = kInvalidAbilityHandle;
        AbilityId definition = kInvalidAbility;
    };

    struct ActiveAbilityState {
        AbilityHandle handle = kInvalidAbilityHandle;
        AbilityId definition = kInvalidAbility;
        u32 remaining_ticks = 0;
    };

    struct CooldownState {
        AbilityId definition = kInvalidAbility;
        u32 remaining_ticks = 0;
    };

    struct ActiveEffectState {
        EffectHandle handle = kInvalidEffectHandle;
        EffectId definition = kInvalidEffect;
        u32 stacks = 1;
        u32 remaining_ticks = 0;
        u32 ticks_until_period = 0;
    };

    struct PredictionSnapshot {
        AttributeSet attributes;
        TagContainer owned_tags;
        std::vector<GrantedAbility> granted_abilities;
        std::vector<ActiveAbilityState> active_abilities;
        std::vector<ActiveEffectState> active_effects;
        std::vector<CooldownState> cooldowns;
        AbilityHandle next_ability_handle = 1;
        EffectHandle next_effect_handle = 1;
    };

    struct PredictedEffect {
        EffectHandle handle = kInvalidEffectHandle;
        EffectId definition = kInvalidEffect;
        u32 stacks = 0;
    };

    struct PredictionRecord {
        PredictionKey key = kInvalidPredictionKey;
        PredictionSnapshot before;
        std::vector<GrantedAbility> activated_abilities;
        std::vector<PredictedEffect> applied_effects;
    };

    [[nodiscard]] const GrantedAbility* find_granted(AbilityHandle handle) const;
    [[nodiscard]] ActiveAbilityState* find_active_ability(AbilityHandle handle);
    [[nodiscard]] const ActiveAbilityState* find_active_ability(AbilityHandle handle) const;
    [[nodiscard]] CooldownState* find_cooldown(AbilityId ability);
    [[nodiscard]] const CooldownState* find_cooldown(AbilityId ability) const;

    void begin_prediction_scope(PredictionKey key);
    void note_predicted_ability(PredictionKey key, AbilityHandle handle, AbilityId definition);
    void note_predicted_effect(PredictionKey key, EffectHandle handle, EffectId definition, u32 stacks);

    void recompute_attributes();
    void apply_base_modifiers(const std::vector<AttributeModifier>& modifiers, u32 stacks);
    void execute_periodic(const EffectDefinition& definition, u32 stacks);
    void start_cooldown(AbilityId ability);
    void end_ability_at(usize index, bool cancelled);
    void erase_effect_at(usize index);
    void push_event(AbilityEventType type, AbilityHandle ability, AbilityId ability_id, EffectHandle effect,
                    EffectId effect_id, u32 stacks, PredictionKey key);

    TagRegistry tags_;
    AttributeSet attributes_;
    TagContainer owned_tags_;
    TagContainer blocked_ability_tags_;

    std::vector<AbilityDefinition> abilities_;
    std::unordered_map<std::string, AbilityId> ability_lookup_;
    std::vector<EffectDefinition> effects_;
    std::unordered_map<std::string, EffectId> effect_lookup_;

    std::vector<GrantedAbility> granted_abilities_;
    std::vector<ActiveAbilityState> active_abilities_;
    std::vector<ActiveEffectState> active_effects_;
    std::vector<CooldownState> cooldowns_;

    std::vector<AbilityEvent> events_;
    std::map<PredictionKey, PredictionRecord> predictions_;

    u32 fixed_rate_ = 60;
    u64 tick_count_ = 0;
    AbilityHandle next_ability_handle_ = 1;
    EffectHandle next_effect_handle_ = 1;
    PredictionKey next_prediction_key_ = 1;
    u64 rejected_predictions_ = 0;
    bool authoritative_ = true;
};

} // namespace whale::game::ability
