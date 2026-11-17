#pragma once

#include "whale/core/Config.h"

#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale::game::ability {

using AttributeId = u32;
inline constexpr AttributeId kInvalidAttribute = 0;

enum class ModifierOp : u8 {
 // Added to the base before multiplication.
    Add,
 // Multiplied compound: two 1.5 multipliers produce 2.25.
    Multiply,
 // Replaces the computed value. The last active override wins.
    Override,
};

struct AttributeModifier {
    AttributeId attribute = kInvalidAttribute;
    ModifierOp op = ModifierOp::Add;
    f32 magnitude = 0.0f;
};

// Base/current attribute storage. Current values are derived from the base plus
// the modifiers of every active gameplay effect, then clamped. Keeping the base
// as the source of truth means removing an effect cannot leave drift behind.
//
// This is deliberately simpler than the reference's evaluation channels: Add is summed,
// Multiply is compounded, Override wins last, and the result is clamped to
// [min, max].
class AttributeSet {
public:
    AttributeId register_attribute(std::string_view name, f32 base = 0.0f,
                                   f32 min = std::numeric_limits<f32>::lowest(),
                                   f32 max = std::numeric_limits<f32>::max());
    [[nodiscard]] AttributeId find_attribute(std::string_view name) const;
    [[nodiscard]] bool is_valid(AttributeId attribute) const {
        return attribute != kInvalidAttribute && static_cast<usize>(attribute) <= definitions_.size();
    }
    [[nodiscard]] const std::string& name(AttributeId attribute) const;
    [[nodiscard]] usize size() const noexcept { return definitions_.size(); }

    [[nodiscard]] f32 base(AttributeId attribute) const;
    [[nodiscard]] f32 current(AttributeId attribute) const;
    [[nodiscard]] f32 min_value(AttributeId attribute) const;
    [[nodiscard]] f32 max_value(AttributeId attribute) const;

 // Sets the base and clamps it to the attribute range. The caller is
 // responsible for recomputing current values afterwards.
    void set_base(AttributeId attribute, f32 value);
 // Adds `delta` to the base and clamps. Used by instant and periodic effects.
    void adjust_base(AttributeId attribute, f32 delta);

 // Recomputes every current value from base + modifiers.
    void recompute(const std::vector<AttributeModifier>& modifiers);

    [[nodiscard]] u64 hash() const;

private:
    struct Definition {
        std::string name;
        f32 min = 0.0f;
        f32 max = 0.0f;
    };

    [[nodiscard]] f32 clamp(AttributeId attribute, f32 value) const;

    std::vector<Definition> definitions_;
    std::vector<f32> base_;
    std::vector<f32> current_;
    std::unordered_map<std::string, AttributeId> lookup_;
};

} // namespace whale::game::ability
