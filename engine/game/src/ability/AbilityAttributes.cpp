#include "whale/game/ability/AbilityAttributes.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace whale::game::ability {
namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

u64 mix(u64 hash, u64 value) {
    hash ^= value;
    hash *= kFnvPrime;
    return hash;
}

u64 mix_float(u64 hash, f32 value) {
    return mix(hash, std::bit_cast<u32>(value));
}

} // namespace

AttributeId AttributeSet::register_attribute(std::string_view name, f32 base, f32 min, f32 max) {
    if (name.empty()) {
        return kInvalidAttribute;
    }
    if (const auto it = lookup_.find(std::string(name)); it != lookup_.end()) {
        return it->second;
    }
    if (max < min) {
        std::swap(min, max);
    }

    definitions_.push_back(Definition{std::string(name), min, max});
    const AttributeId id = static_cast<AttributeId>(definitions_.size());
    const f32 clamped = std::clamp(base, min, max);
    base_.push_back(clamped);
    current_.push_back(clamped);
    lookup_.emplace(definitions_.back().name, id);
    return id;
}

AttributeId AttributeSet::find_attribute(std::string_view name) const {
    const auto it = lookup_.find(std::string(name));
    return it == lookup_.end() ? kInvalidAttribute : it->second;
}

const std::string& AttributeSet::name(AttributeId attribute) const {
    static const std::string kEmpty;
    return is_valid(attribute) ? definitions_[attribute - 1].name : kEmpty;
}

f32 AttributeSet::min_value(AttributeId attribute) const {
    return is_valid(attribute) ? definitions_[attribute - 1].min : 0.0f;
}

f32 AttributeSet::max_value(AttributeId attribute) const {
    return is_valid(attribute) ? definitions_[attribute - 1].max : 0.0f;
}

f32 AttributeSet::base(AttributeId attribute) const {
    return is_valid(attribute) ? base_[attribute - 1] : 0.0f;
}

f32 AttributeSet::current(AttributeId attribute) const {
    return is_valid(attribute) ? current_[attribute - 1] : 0.0f;
}

f32 AttributeSet::clamp(AttributeId attribute, f32 value) const {
    const Definition& definition = definitions_[attribute - 1];
    return std::clamp(value, definition.min, definition.max);
}

void AttributeSet::set_base(AttributeId attribute, f32 value) {
    if (!is_valid(attribute) || !std::isfinite(value)) {
        return;
    }
    base_[attribute - 1] = clamp(attribute, value);
}

void AttributeSet::adjust_base(AttributeId attribute, f32 delta) {
    if (!is_valid(attribute) || !std::isfinite(delta)) {
        return;
    }
    set_base(attribute, base_[attribute - 1] + delta);
}

void AttributeSet::recompute(const std::vector<AttributeModifier>& modifiers) {
    for (usize index = 0; index < definitions_.size(); ++index) {
        const AttributeId attribute = static_cast<AttributeId>(index + 1);
        f32 add = 0.0f;
        f32 multiply = 1.0f;
        bool has_override = false;
        f32 override_value = 0.0f;

        for (const AttributeModifier& modifier : modifiers) {
            if (modifier.attribute != attribute || !std::isfinite(modifier.magnitude)) {
                continue;
            }
            switch (modifier.op) {
            case ModifierOp::Add:
                add += modifier.magnitude;
                break;
            case ModifierOp::Multiply:
                multiply *= modifier.magnitude;
                break;
            case ModifierOp::Override:
                has_override = true;
                override_value = modifier.magnitude;
                break;
            }
        }

        f32 value = (base_[index] + add) * multiply;
        if (has_override) {
            value = override_value;
        }
        current_[index] = clamp(attribute, value);
    }
}

u64 AttributeSet::hash() const {
    u64 value = kFnvOffset;
    value = mix(value, definitions_.size());
    for (usize index = 0; index < definitions_.size(); ++index) {
        value = mix_float(value, base_[index]);
        value = mix_float(value, current_[index]);
    }
    return value;
}

} // namespace whale::game::ability
