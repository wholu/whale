#pragma once

#include "whale/editor/UndoStack.h"
#include "whale/editor/reflect/Property.h"
#include "whale/scene/ComponentTypeId.h"
#include "whale/scene/Entity.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale {
class Registry;
}

namespace whale::editor {

// Editor-side description of a property value. The inspector and the property matrix
// share this single table so a kind added to reflection cannot silently disappear from
// one of the two surfaces.
[[nodiscard]] u32 property_lane_count(PropertyKind kind);
// Byte width of the inline value. Zero means the kind is not safe to copy or compare
// with memcpy (String owns memory; it is handled by the single-selection name editor).
[[nodiscard]] u32 property_value_size(PropertyKind kind);
[[nodiscard]] bool property_is_trivially_copyable(PropertyKind kind);
[[nodiscard]] const char* property_kind_name(PropertyKind kind);

// State of one property across every target of a MultiEditSet.
struct PropertyCompare {
    // The kind can be compared and written byte-wise.
    bool supported = true;
    // supported && writable (!PropertyReadOnly) && every target has the component.
    bool editable = true;
    // Every target has identical bytes (and every vector lane is identical).
    bool uniform = true;
    // For vector-like kinds, bit N is set when lane N differs. Scalars use bit 0.
    u32 mixed_axes = 0;
};

// The selected entities that share one reflected component. Every target's component
// base is resolved through the registry on demand, so a structural change between a
// gesture's first and last frame cannot leave a dangling pointer.
class MultiEditSet {
public:
    MultiEditSet() = default;

    // Binds the entities that are live and currently have `component`. Missing entities
    // are skipped, which is what the property matrix needs to explain a mixed selection.
    [[nodiscard]] static MultiEditSet bind(Registry& registry, std::span<const Entity> entities,
                                           const ReflectedComponentInfo& component);

    [[nodiscard]] bool empty() const { return entities_.empty(); }
    [[nodiscard]] usize size() const { return entities_.size(); }
    [[nodiscard]] ComponentTypeId type() const { return type_; }
    [[nodiscard]] const TypeInfo* type_info() const { return type_info_; }
    [[nodiscard]] const ReflectedComponentInfo* component() const { return component_; }
    [[nodiscard]] std::span<const Entity> entities() const { return entities_; }

    [[nodiscard]] Entity entity(usize index) const;
    // Component base for target `index`, or null when it disappeared.
    [[nodiscard]] void* data(usize index) const;
    [[nodiscard]] const std::byte* value(usize index, const PropertyInfo& property) const;

    [[nodiscard]] usize index_of(Entity entity) const;

    [[nodiscard]] PropertyCompare compare(const PropertyInfo& property) const;

    // Writes the same inline value to every target. Returns the number of targets whose
    // bytes changed. Marks TransformComponent dirty so the viewport follows a drag.
    usize write_all(const PropertyInfo& property, const void* value);
    // Writes only the selected vector lanes (bit N = lane N; bit 0 for scalars). A mixed
    // axis edit must not collapse the lanes the targets disagree on.
    usize write_lanes(const PropertyInfo& property, u32 lane_mask, const void* value);
    // Copies the source target's value to every other target (used by matrix cells).
    usize spread_from(usize source, const PropertyInfo& property);

private:
    Registry* registry_ = nullptr;
    const ReflectedComponentInfo* component_ = nullptr;
    const TypeInfo* type_info_ = nullptr;
    ComponentTypeId type_ = kInvalidComponentTypeId;
    std::vector<Entity> entities_;
};

// Reflected components present on every entity in `entities`, in stable inspector order.
// An empty selection or any entity missing a component removes it from the result.
[[nodiscard]] std::vector<const ReflectedComponentInfo*> common_components(
    Registry& registry, std::span<const Entity> entities);

// One batch gesture over a MultiEditSet. begin() captures every target's whole component
// (the per-target baseline); commit() records exactly one UndoStack entry containing all
// targets' before/after bytes, or nothing when no target changed.
class MultiEditTransaction {
public:
    MultiEditTransaction() = default;

    bool begin(const MultiEditSet& targets);
    [[nodiscard]] bool active() const { return active_; }
    [[nodiscard]] usize target_count() const { return targets_.size(); }
    [[nodiscard]] const MultiEditSet& targets() const { return targets_; }

    usize write_all(const PropertyInfo& property, const void* value);
    usize write_lanes(const PropertyInfo& property, u32 lane_mask, const void* value);
    usize spread_from(usize source, const PropertyInfo& property);

    // Records one undo entry. `label` is the property or command name; the final entry is
    // "Set <label> on <n> entities". Returns true when an entry was recorded.
    bool commit(UndoStack& undo, std::string_view label);

    // Restores every target baseline without recording history.
    void cancel();

private:
    MultiEditSet targets_;
    std::vector<std::vector<u8>> before_;
    bool active_ = false;
};

} // namespace whale::editor
