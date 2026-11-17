#include "whale/editor/MultiEdit.h"

#include "whale/editor/EditorComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/RenderPacket.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace whale::editor {
namespace {

bool value_in_bounds(const TypeInfo* type_info, const PropertyInfo& property, u32 size) {
    return type_info != nullptr && size != 0 && property.offset <= type_info->size &&
           size <= type_info->size - property.offset;
}

void touch_component(ComponentTypeId type, void* data) {
    if (type != type_id<TransformComponent>() || data == nullptr) {
        return;
    }
    auto* transform = static_cast<TransformComponent*>(data);
    transform->local_dirty = true;
    transform->world_dirty = true;
}

std::string plural_entities(usize count) {
    return std::to_string(count) + (count == 1 ? " entity" : " entities");
}

} // namespace

u32 property_lane_count(PropertyKind kind) {
    switch (kind) {
    case PropertyKind::Vec2:
        return 2;
    case PropertyKind::Vec3:
        return 3;
    case PropertyKind::Vec4:
    case PropertyKind::Quat:
    case PropertyKind::ColorSrgb:
        return 4;
    case PropertyKind::Bool:
    case PropertyKind::I32:
    case PropertyKind::U32:
    case PropertyKind::F32:
    case PropertyKind::Enum:
    case PropertyKind::String:
        return 1;
    }
    return 1;
}

u32 property_value_size(PropertyKind kind) {
    switch (kind) {
    case PropertyKind::Bool:
        return 1;
    case PropertyKind::I32:
    case PropertyKind::U32:
    case PropertyKind::F32:
    case PropertyKind::Enum:
        return 4;
    case PropertyKind::Vec2:
        return 8;
    case PropertyKind::Vec3:
        return 12;
    case PropertyKind::Vec4:
    case PropertyKind::Quat:
    case PropertyKind::ColorSrgb:
        return 16;
    case PropertyKind::String:
        // std::string owns storage; a byte snapshot would corrupt it. The name field is
        // edited explicitly by the single-selection inspector and by the rename path.
        return 0;
    }
    return 0;
}

bool property_is_trivially_copyable(PropertyKind kind) {
    return property_value_size(kind) != 0;
}

const char* property_kind_name(PropertyKind kind) {
    switch (kind) {
    case PropertyKind::Bool:
        return "bool";
    case PropertyKind::I32:
        return "i32";
    case PropertyKind::U32:
        return "u32";
    case PropertyKind::F32:
        return "f32";
    case PropertyKind::Vec2:
        return "Vec2";
    case PropertyKind::Vec3:
        return "Vec3";
    case PropertyKind::Vec4:
        return "Vec4";
    case PropertyKind::Quat:
        return "Quat";
    case PropertyKind::ColorSrgb:
        return "Color";
    case PropertyKind::String:
        return "String";
    case PropertyKind::Enum:
        return "Enum";
    }
    return "Unknown";
}

MultiEditSet MultiEditSet::bind(Registry& registry, std::span<const Entity> entities,
                                const ReflectedComponentInfo& component) {
    MultiEditSet set;
    set.registry_ = &registry;
    set.component_ = &component;
    set.type_ = component.type;
    set.type_info_ = component.type_info;
    if (component.has == nullptr) {
        return set;
    }
    set.entities_.reserve(entities.size());
    for (Entity entity : entities) {
        if (entity == kInvalidEntity || !registry.valid(entity) || !component.has(registry, entity)) {
            continue;
        }
        set.entities_.push_back(entity);
    }
    return set;
}

Entity MultiEditSet::entity(usize index) const {
    return index < entities_.size() ? entities_[index] : kInvalidEntity;
}

void* MultiEditSet::data(usize index) const {
    if (index >= entities_.size() || registry_ == nullptr || component_ == nullptr ||
        component_->get == nullptr) {
        return nullptr;
    }
    return component_->get(*registry_, entities_[index]);
}

const std::byte* MultiEditSet::value(usize index, const PropertyInfo& property) const {
    const u32 size = property_value_size(property.kind);
    if (!value_in_bounds(type_info_, property, size)) {
        return nullptr;
    }
    const auto* base = static_cast<const std::byte*>(data(index));
    return base == nullptr ? nullptr : base + property.offset;
}

usize MultiEditSet::index_of(Entity entity) const {
    const auto it = std::find(entities_.begin(), entities_.end(), entity);
    return it == entities_.end() ? static_cast<usize>(-1)
                                 : static_cast<usize>(it - entities_.begin());
}

PropertyCompare MultiEditSet::compare(const PropertyInfo& property) const {
    PropertyCompare result;
    const u32 size = property_value_size(property.kind);
    if (type_info_ == nullptr || !value_in_bounds(type_info_, property, size)) {
        result.supported = false;
        result.editable = false;
        return result;
    }
    result.editable = (property.flags & PropertyReadOnly) == 0;
    if (entities_.empty()) {
        result.editable = false;
        return result;
    }

    const std::byte* first = value(0, property);
    if (first == nullptr) {
        result.supported = false;
        result.editable = false;
        return result;
    }

    const u32 lanes = property_lane_count(property.kind);
    for (usize index = 1; index < entities_.size(); ++index) {
        const std::byte* current = value(index, property);
        if (current == nullptr) {
            result.supported = false;
            result.editable = false;
            return result;
        }
        if (std::memcmp(first, current, size) == 0) {
            continue;
        }
        result.uniform = false;
        if (lanes <= 1) {
            result.mixed_axes |= 1u;
            continue;
        }
        // Vector lanes are four bytes wide for every multi-lane kind (Vec2/3/4, Quat,
        // ColorSrgb). Per-axis markers drive the inspector's mixed-lane display and let
        // one axis be edited without touching the lanes the targets agree on.
        for (u32 lane = 0; lane < lanes; ++lane) {
            if (std::memcmp(first + lane * 4u, current + lane * 4u, 4u) != 0) {
                result.mixed_axes |= 1u << lane;
            }
        }
    }
    return result;
}

usize MultiEditSet::write_all(const PropertyInfo& property, const void* value) {
    return write_lanes(property, 0xFFFFFFFFu, value);
}

usize MultiEditSet::write_lanes(const PropertyInfo& property, u32 lane_mask, const void* value) {
    if (value == nullptr || lane_mask == 0u || (property.flags & PropertyReadOnly) != 0) {
        return 0;
    }
    const u32 size = property_value_size(property.kind);
    if (!value_in_bounds(type_info_, property, size)) {
        return 0;
    }
    const u32 lanes = property_lane_count(property.kind);
    const u32 lane_size = lanes > 1 ? size / lanes : size;
    u32 valid_mask = 0;
    for (u32 lane = 0; lane < lanes; ++lane) {
        valid_mask |= 1u << lane;
    }
    lane_mask &= valid_mask;
    if (lane_mask == 0u) {
        return 0;
    }

    usize changed = 0;
    for (usize index = 0; index < entities_.size(); ++index) {
        void* base = data(index);
        if (base == nullptr) {
            continue;
        }
        auto* destination = static_cast<std::byte*>(base) + property.offset;
        bool target_changed = false;
        for (u32 lane = 0; lane < lanes; ++lane) {
            if ((lane_mask & (1u << lane)) == 0u) {
                continue;
            }
            const auto* source =
                static_cast<const std::byte*>(value) + static_cast<usize>(lane) * lane_size;
            std::byte* lane_destination = destination + static_cast<usize>(lane) * lane_size;
            if (std::memcmp(lane_destination, source, lane_size) == 0) {
                continue;
            }
            std::memcpy(lane_destination, source, lane_size);
            target_changed = true;
        }
        if (target_changed) {
            touch_component(type_, base);
            ++changed;
        }
    }
    return changed;
}

usize MultiEditSet::spread_from(usize source, const PropertyInfo& property) {
    const std::byte* value_bytes = value(source, property);
    if (value_bytes == nullptr) {
        return 0;
    }
    // The destination may alias the source; write_all only skips a target when its bytes
    // already match, so the source itself is a harmless no-op.
    return write_all(property, value_bytes);
}

std::vector<const ReflectedComponentInfo*> common_components(
    Registry& registry, std::span<const Entity> entities) {
    std::vector<const ReflectedComponentInfo*> common;
    if (entities.empty()) {
        return common;
    }
    for (const ReflectedComponentInfo& info : TypeRegistry::instance().components()) {
        if (info.has == nullptr) {
            continue;
        }
        const bool present_on_all = std::all_of(entities.begin(), entities.end(),
                                                [&registry, &info](Entity entity) {
                                                    return entity != kInvalidEntity &&
                                                           registry.valid(entity) &&
                                                           info.has(registry, entity);
                                                });
        if (present_on_all) {
            common.push_back(&info);
        }
    }
    std::sort(common.begin(), common.end(),
              [](const ReflectedComponentInfo* a, const ReflectedComponentInfo* b) {
                  const auto priority = [](const ReflectedComponentInfo* info) {
                      if (info->type == type_id<TransformComponent>()) {
                          return 0;
                      }
                      if (info->type == type_id<NameComponent>()) {
                          return 1;
                      }
                      if (info->type == type_id<RenderableComponent>()) {
                          return 2;
                      }
                      if (info->type == type_id<EditorMaterialComponent>()) {
                          return 3;
                      }
                      return 4;
                  };
                  const int pa = priority(a);
                  const int pb = priority(b);
                  return pa != pb ? pa < pb : a->name < b->name;
              });
    return common;
}

bool MultiEditTransaction::begin(const MultiEditSet& targets) {
    if (active_ || targets.empty() || targets.type_info() == nullptr ||
        targets.type_info()->size == 0) {
        return false;
    }
    targets_ = targets;
    before_.clear();
    before_.resize(targets_.size());
    for (usize index = 0; index < targets_.size(); ++index) {
        void* base = targets_.data(index);
        if (base == nullptr) {
            continue;
        }
        before_[index].resize(targets_.type_info()->size);
        std::memcpy(before_[index].data(), base, before_[index].size());
    }
    active_ = true;
    return true;
}

usize MultiEditTransaction::write_all(const PropertyInfo& property, const void* value) {
    return active_ ? targets_.write_all(property, value) : 0;
}

usize MultiEditTransaction::write_lanes(const PropertyInfo& property, u32 lane_mask,
                                        const void* value) {
    return active_ ? targets_.write_lanes(property, lane_mask, value) : 0;
}

usize MultiEditTransaction::spread_from(usize source, const PropertyInfo& property) {
    return active_ ? targets_.spread_from(source, property) : 0;
}

bool MultiEditTransaction::commit(UndoStack& undo, std::string_view label) {
    if (!active_) {
        return false;
    }
    active_ = false;

    std::vector<std::vector<u8>> after(targets_.size());
    bool changed = false;
    for (usize index = 0; index < targets_.size(); ++index) {
        void* base = targets_.data(index);
        if (base == nullptr) {
            continue;
        }
        after[index].resize(targets_.type_info()->size);
        std::memcpy(after[index].data(), base, after[index].size());
        if (before_[index].size() != after[index].size() ||
            std::memcmp(before_[index].data(), after[index].data(), after[index].size()) != 0) {
            changed = true;
        }
    }
    if (!changed) {
        before_.clear();
        return false;
    }

    auto before = std::make_shared<const std::vector<std::vector<u8>>>(std::move(before_));
    auto after_bytes = std::make_shared<const std::vector<std::vector<u8>>>(std::move(after));
    const MultiEditSet targets = targets_;

    const auto apply = [targets](const std::vector<std::vector<u8>>& bytes) {
        for (usize index = 0; index < targets.size() && index < bytes.size(); ++index) {
            void* base = targets.data(index);
            if (base == nullptr || bytes[index].empty()) {
                continue;
            }
            std::memcpy(base, bytes[index].data(), bytes[index].size());
            touch_component(targets.type(), base);
        }
    };

    std::string name = "Set ";
    name += label.empty() ? std::string_view("value") : label;
    name += " on ";
    name += plural_entities(targets.size());

    // Tag the stable Entity ids of every target so an opt-in completion observer
    // can report which objects an undo/redo restored. The ids are copied out of
    // the set: a selection may change after this gesture has been recorded.
    std::vector<u64> affected;
    affected.reserve(targets.size());
    for (Entity entity : targets.entities()) {
        affected.push_back(static_cast<u64>(entity));
    }
    undo.record_affected(std::move(name), [apply, before]() { apply(*before); },
                         [apply, after_bytes]() { apply(*after_bytes); }, affected);
    return true;
}

void MultiEditTransaction::cancel() {
    if (!active_) {
        return;
    }
    active_ = false;
    for (usize index = 0; index < targets_.size() && index < before_.size(); ++index) {
        void* base = targets_.data(index);
        if (base == nullptr || before_[index].empty()) {
            continue;
        }
        std::memcpy(base, before_[index].data(), before_[index].size());
        touch_component(targets_.type(), base);
    }
    before_.clear();
}

} // namespace whale::editor
