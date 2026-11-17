#include "whale/editor/EditorContext.h"

#include "whale/core/NameValidation.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/EditorScene.h"
#include "whale/editor/MultiEdit.h"
#include "whale/editor/reflect/Property.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "PropertyWidgets.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {
namespace {

class InspectorPanel final : public Panel {
public:
    const char* name() const override { return inspector_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.inspector) {
            finish_multi_pending(context);
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.inspector)) {
            finish_multi_pending(context);
            ImGui::End();
            return;
        }

        context.selection.prune(context.scene.registry());
        const Entity entity = context.selection.active();
        if (entity == kInvalidEntity || !context.scene.registry().valid(entity)) {
            finish_multi_pending(context);
            ImGui::Spacing();
            ImGui::TextDisabled("No entity selected.");
            ImGui::TextWrapped("Select an entity in the Hierarchy to edit its components.");
            ImGui::End();
            return;
        }

        if (context.selection.size() > 1) {
            draw_multi(context);
            ImGui::End();
            return;
        }
        finish_multi_pending(context);

        draw_name(context, entity);

        std::vector<const ReflectedComponentInfo*> components;
        for (const ReflectedComponentInfo& info : TypeRegistry::instance().components()) {
            if (info.type == type_id<NameComponent>()) {
                // The name is the inspector header; do not draw an empty second section.
                continue;
            }
            if (info.has(context.scene.registry(), entity)) {
                components.push_back(&info);
            }
        }
        std::sort(components.begin(), components.end(),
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

        for (const ReflectedComponentInfo* info : components) {
            draw_component(context, entity, *info);
        }

        ImGui::Separator();
        if (ImGui::Button("Add Component")) {
            ImGui::OpenPopup("##add_component");
        }
        if (ImGui::BeginPopup("##add_component")) {
            bool any = false;
            for (const ReflectedComponentInfo& info : TypeRegistry::instance().components()) {
                if (!info.addable || info.has(context.scene.registry(), entity) || info.add == nullptr) {
                    continue;
                }
                any = true;
                if (ImGui::MenuItem(info.name.data())) {
                    context.history.begin("Add Component");
                    info.add(context.scene.registry(), entity);
                    if (context.history.commit()) {
                        context.document.mark_dirty();
                    }
                    break;
                }
            }
            if (!any) {
                ImGui::TextDisabled("All components present");
            }
            ImGui::EndPopup();
        }
        ImGui::End();
    }

private:
    struct PendingEdit {
        bool active = false;
        Entity entity = kInvalidEntity;
        ComponentTypeId type = kInvalidComponentTypeId;
        std::vector<u8> before;
    };

    struct MultiPendingEdit {
        bool active = false;
        ComponentTypeId type = kInvalidComponentTypeId;
        const PropertyInfo* property = nullptr;
        MultiEditTransaction transaction;
    };

    void finish_multi_pending(EditorContext& context) {
        if (!multi_pending_.active) {
            return;
        }
        const std::string label = multi_pending_.property != nullptr
                                      ? std::string(multi_pending_.property->name)
                                      : std::string("value");
        if (multi_pending_.transaction.commit(context.undo, label)) {
            context.document.mark_dirty();
        }
        multi_pending_ = MultiPendingEdit{};
    }

    void draw_multi(EditorContext& context) {
        const std::vector<Entity>& entities = context.selection.entities();
        ImGui::Text("%zu entities selected", entities.size());
        if (const NameComponent* active =
                context.scene.registry().try_get<NameComponent>(context.selection.active())) {
            ImGui::SameLine();
            ImGui::TextDisabled("(active: %s)", active->name.c_str());
        }
        ImGui::TextDisabled("Common components only; an em dash marks a mixed value.");
        ImGui::Spacing();

        std::vector<const ReflectedComponentInfo*> components =
            common_components(context.scene.registry(), entities);
        if (components.empty()) {
            ImGui::TextWrapped("The selection shares no reflected component.");
            return;
        }
        for (const ReflectedComponentInfo* info : components) {
            if (info->type == type_id<NameComponent>()) {
                // The name is the single-selection header; a multi-selection keeps the
                // per-entity names and edits them from the hierarchy rename path.
                continue;
            }
            draw_multi_component(context, entities, *info);
        }
        ImGui::Separator();
        ImGui::TextDisabled("One edit is recorded as one undo step for every selected entity.");
    }

    void draw_multi_component(EditorContext& context, const std::vector<Entity>& entities,
                              const ReflectedComponentInfo& info) {
        if (info.type_info == nullptr) {
            return;
        }
        ImGui::PushID(static_cast<int>(info.type));
        const bool open = ImGui::CollapsingHeader(info.name.data(), ImGuiTreeNodeFlags_DefaultOpen);
        if (!open) {
            ImGui::PopID();
            return;
        }
        MultiEditSet set = MultiEditSet::bind(context.scene.registry(), entities, info);
        if (set.empty()) {
            ImGui::TextDisabled("(no targets)");
            ImGui::PopID();
            return;
        }
        if (info.type_info->properties.empty()) {
            ImGui::TextDisabled("Tag component present on all %zu entities", entities.size());
            ImGui::PopID();
            return;
        }

        usize source = set.index_of(context.selection.active());
        if (source == static_cast<usize>(-1)) {
            source = 0;
        }

        constexpr ImGuiTableFlags flags = ImGuiTableFlags_SizingFixedFit |
                                          ImGuiTableFlags_Resizable |
                                          ImGuiTableFlags_NoSavedSettings;
        if (ImGui::BeginTable("##multi_properties", 2, flags)) {
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.34f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.66f);
            for (const PropertyInfo& property : info.type_info->properties) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(property.name.data());
                if (!property.units.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(%.*s)", static_cast<int>(property.units.size()),
                                        property.units.data());
                }
                if (!property.tooltip.empty() && ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", property.tooltip.data());
                }
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                draw_multi_property(context, set, source, info, property);
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }

    void draw_multi_property(EditorContext& context, MultiEditSet& set, usize source,
                             const ReflectedComponentInfo& info, const PropertyInfo& property) {
        const PropertyCompare state = set.compare(property);
        if (!state.supported) {
            ImGui::TextDisabled("%s (edit in single selection)", property_kind_name(property.kind));
            return;
        }
        const u32 size = property_value_size(property.kind);
        std::array<u8, 16> scratch{};
        std::array<u8, 16> original{};
        const std::byte* value = set.value(source, property);
        if (value == nullptr || size > scratch.size()) {
            ImGui::TextDisabled("—");
            return;
        }
        std::memcpy(scratch.data(), value, size);
        std::memcpy(original.data(), value, size);

        ImGui::PushID(static_cast<int>(property.offset));
        ImGui::BeginDisabled(!state.editable);
        const detail::ValueEditResult result =
            detail::draw_property_control(info, property, scratch.data(), !state.uniform,
                                          state.mixed_axes, &context.editor_scene);
        ImGui::EndDisabled();

        if (result.changed && state.editable) {
            const u32 changed_axes =
                detail::changed_lane_mask(property, original.data(), scratch.data());
            if (changed_axes != 0u) {
                if (!multi_pending_.active || multi_pending_.type != info.type ||
                    multi_pending_.property != &property) {
                    finish_multi_pending(context);
                    multi_pending_.type = info.type;
                    multi_pending_.property = &property;
                    multi_pending_.active = multi_pending_.transaction.begin(set);
                }
                if (multi_pending_.active) {
                    (void)multi_pending_.transaction.write_lanes(property, changed_axes,
                                                                 scratch.data());
                    context.document.mark_dirty();
                }
            }
        }
        if ((result.deactivated || result.discrete) && multi_pending_.active) {
            finish_multi_pending(context);
        }
        ImGui::PopID();
    }

    void draw_name(EditorContext& context, Entity entity) {
        NameComponent* component = context.scene.registry().try_get<NameComponent>(entity);
        if (component == nullptr) {
            if (ImGui::Button("Add Name")) {
                context.scene.registry().emplace<NameComponent>(entity, NameComponent{"Entity"});
            }
            return;
        }
        char buffer[256] = {};
        std::snprintf(buffer, sizeof(buffer), "%s", component->name.c_str());
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText("##name", buffer, sizeof(buffer))) {
            component->name = buffer;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
            ImGui::SetTooltip("Entity %u", entity);
        }
        if (ImGui::IsItemActivated()) {
            name_before_ = component->name;
            name_entity_ = entity;
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && name_entity_ == entity) {
            // InputText has already written the proposed value into the component.
            // The shared commit seam either keeps it (one "Rename" record plus a
            // dirty document) or restores the activation-time name and records
            // nothing. With the opt-in switch off this is the historical
            // always-accept path; undo/redo closures are unchanged.
            (void)core::commit_rename(
                name_before_, component->name,
                [component](std::string_view value) { component->name = std::string(value); },
                [component, this]() { component->name = name_before_; },
                [&context, entity](std::string_view before, const std::string& after) {
                    const std::string before_copy(before);
                    context.undo.record("Rename", [&context, entity, before_copy]() {
                        if (NameComponent* name =
                                context.scene.registry().try_get<NameComponent>(entity)) {
                            name->name = before_copy;
                        }
                    }, [&context, entity, after]() {
                        if (NameComponent* name =
                                context.scene.registry().try_get<NameComponent>(entity)) {
                            name->name = after;
                        }
                    });
                },
                [&context]() { context.document.mark_dirty(); });
            name_entity_ = kInvalidEntity;
        }
    }

    void draw_component(EditorContext& context, Entity entity, const ReflectedComponentInfo& info) {
        if (info.type_info == nullptr) {
            return;
        }
        const TypeInfo& type = *info.type_info;
        ImGui::PushID(static_cast<int>(info.type));
        bool open = ImGui::CollapsingHeader(info.name.data(), ImGuiTreeNodeFlags_DefaultOpen);
        if (!open) {
            ImGui::PopID();
            return;
        }
        if (info.removable && info.remove != nullptr) {
            if (ImGui::SmallButton("Remove")) {
                context.history.begin("Remove Component");
                info.remove(context.scene.registry(), entity);
                if (info.type == type_id<TransformComponent>()) {
                    context.scene.transforms().mark_transform_dirty(entity);
                }
                if (context.history.commit()) {
                    context.document.mark_dirty();
                }
                ImGui::PopID();
                return;
            }
        }

        void* base = info.get(context.scene.registry(), entity);
        if (base == nullptr) {
            ImGui::TextDisabled("(empty)");
            ImGui::PopID();
            return;
        }

        const bool compact = ImGui::GetContentRegionAvail().x < 380.0f;
        if (compact) {
            // Below ~380 px the two-column table leaves no room for a vec3/quat: stack
            // the label above a full-width value row instead.
            for (const PropertyInfo& property : type.properties) {
                if (property.kind == PropertyKind::String) {
                    continue;
                }
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(property.name.data());
                if (!property.tooltip.empty() && ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", property.tooltip.data());
                }
                ImGui::SetNextItemWidth(-FLT_MIN);
                draw_property(context, entity, info, property, base);
            }
        } else if (ImGui::BeginTable("##properties", 2,
                                     ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_Resizable |
                                         ImGuiTableFlags_NoSavedSettings)) {
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.36f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.64f);
            for (const PropertyInfo& property : type.properties) {
                if (property.kind == PropertyKind::String) {
                    continue;
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(property.name.data());
                if (!property.tooltip.empty() && ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", property.tooltip.data());
                }
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                draw_property(context, entity, info, property, base);
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }

    void begin_snapshot(EditorContext& context, Entity entity, const ReflectedComponentInfo& info,
                        const TypeInfo& type) {
        if (pending_.active) {
            return;
        }
        if (void* base = info.get(context.scene.registry(), entity)) {
            pending_.active = true;
            pending_.entity = entity;
            pending_.type = info.type;
            pending_.before.resize(type.size);
            std::memcpy(pending_.before.data(), base, type.size);
        }
    }

    void finish_snapshot(EditorContext& context) {
        if (!pending_.active) {
            return;
        }
        pending_.active = false;
        const ReflectedComponentInfo* info = TypeRegistry::instance().component(pending_.type);
        if (info == nullptr || info->type_info == nullptr) {
            return;
        }
        void* base = info->get(context.scene.registry(), pending_.entity);
        if (base == nullptr) {
            return;
        }
        const usize size = info->type_info->size;
        if (pending_.before.size() != size ||
            std::memcmp(pending_.before.data(), base, size) == 0) {
            return;
        }
        auto before = std::make_shared<std::vector<u8>>(pending_.before);
        auto after = std::make_shared<std::vector<u8>>(static_cast<usize>(size));
        std::memcpy(after->data(), base, size);
        const Entity entity = pending_.entity;
        const ComponentTypeId type = pending_.type;
        const auto apply = [&context, entity, type](const std::shared_ptr<std::vector<u8>>& bytes) {
            const ReflectedComponentInfo* component = TypeRegistry::instance().component(type);
            if (component == nullptr) {
                return;
            }
            if (void* destination = component->get(context.scene.registry(), entity)) {
                std::memcpy(destination, bytes->data(), bytes->size());
                if (type == type_id<TransformComponent>()) {
                    context.scene.transforms().mark_transform_dirty(entity);
                }
            }
        };
        context.undo.record("Edit " + std::string(info->name), [apply, before]() { apply(before); },
                            [apply, after]() { apply(after); });
        context.document.mark_dirty();
    }

    void draw_property(EditorContext& context, Entity entity, const ReflectedComponentInfo& info,
                       const PropertyInfo& property, void* base) {
        auto* data = static_cast<std::byte*>(base) + property.offset;
        bool edited = false;

        if (info.type == type_id<RenderableComponent>() && property.name == "Mesh") {
            u32& mesh = *reinterpret_cast<u32*>(data);
            const u32 count = context.editor_scene.mesh_count();
            if (count == 0u) {
                mesh = 0u;
                ImGui::TextDisabled("<no meshes>");
            } else {
                if (mesh >= count) {
                    mesh = count - 1u;
                    edited = true;
                }
                if (ImGui::BeginCombo("##value", context.editor_scene.mesh_name(mesh))) {
                    for (u32 index = 0; index < count; ++index) {
                        const bool selected = index == mesh;
                        if (ImGui::Selectable(context.editor_scene.mesh_name(index), selected)) {
                            mesh = index;
                            edited = true;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
        } else if (info.type == type_id<RenderableComponent>() && property.name == "Material") {
            u32& material = *reinterpret_cast<u32*>(data);
            // The editor palette owns one material per entity; clamp stale indices so a
            // bad drag cannot make a renderable disappear.
            if (material != 0u) {
                material = 0u;
                edited = true;
            }
            if (ImGui::BeginCombo("##value", "0 (Default)")) {
                if (ImGui::Selectable("0 (Default)", true)) {
                    material = 0u;
                }
                ImGui::EndCombo();
            }
        } else {
            ImGui::BeginDisabled((property.flags & PropertyReadOnly) != 0);
            switch (property.kind) {
            case PropertyKind::Bool:
                edited = ImGui::Checkbox("##value", reinterpret_cast<bool*>(data));
                break;
            case PropertyKind::I32:
                edited = ImGui::DragInt("##value", reinterpret_cast<i32*>(data), property.step,
                                        static_cast<i32>(property.min_value),
                                        static_cast<i32>(property.max_value));
                break;
            case PropertyKind::U32:
                edited = ImGui::DragScalar("##value", ImGuiDataType_U32, data, property.step,
                                           &property.min_value, &property.max_value);
                break;
            case PropertyKind::F32:
                edited = property.max_value > property.min_value
                             ? ImGui::DragFloat("##value", reinterpret_cast<f32*>(data), property.step,
                                                property.min_value, property.max_value, "%.2f")
                             : ImGui::DragFloat("##value", reinterpret_cast<f32*>(data), property.step,
                                                0.0f, 0.0f, "%.2f");
                break;
            case PropertyKind::Vec2:
                edited = ImGui::DragFloat2("##value", reinterpret_cast<f32*>(data), property.step,
                                           0.0f, 0.0f, "%.2f");
                break;
            case PropertyKind::Vec3:
                edited = ImGui::DragFloat3("##value", reinterpret_cast<f32*>(data), property.step,
                                           0.0f, 0.0f, "%.2f");
                break;
            case PropertyKind::Vec4:
                edited = ImGui::DragFloat4("##value", reinterpret_cast<f32*>(data), property.step,
                                           0.0f, 0.0f, "%.2f");
                break;
            case PropertyKind::Quat: {
                f32* values = reinterpret_cast<f32*>(data);
                edited = ImGui::DragFloat4("##value", values, property.step, 0.0f, 0.0f, "%.2f");
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    const f32 length = std::sqrt(values[0] * values[0] + values[1] * values[1] +
                                                 values[2] * values[2] + values[3] * values[3]);
                    if (length > 1.0e-6f) {
                        values[0] /= length;
                        values[1] /= length;
                        values[2] /= length;
                        values[3] /= length;
                    }
                }
                break;
            }
            case PropertyKind::ColorSrgb:
                edited = ImGui::ColorEdit4("##value", reinterpret_cast<f32*>(data),
                                           ImGuiColorEditFlags_Float | ImGuiColorEditFlags_DisplayRGB);
                break;
            case PropertyKind::String:
                break;
            case PropertyKind::Enum:
                break;
            }
            if (ImGui::IsItemActivated()) {
                begin_snapshot(context, entity, info, *info.type_info);
            }
            if (ImGui::IsItemDeactivated()) {
                finish_snapshot(context);
            }
            ImGui::EndDisabled();
        }
        if (edited) {
            context.document.mark_dirty();
        }
    }

    PendingEdit pending_;
    MultiPendingEdit multi_pending_;
    std::string name_before_;
    Entity name_entity_ = kInvalidEntity;
};

} // namespace

std::unique_ptr<Panel> make_inspector_panel() {
    return std::make_unique<InspectorPanel>();
}

} // namespace whale::editor