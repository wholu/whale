#pragma once

#include "whale/editor/EditorScene.h"
#include "whale/editor/MultiEdit.h"
#include "whale/editor/reflect/Property.h"
#include "whale/scene/RenderPacket.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace whale::editor::detail {

struct ValueEditResult {
    bool changed = false;
    // The item lost active state this frame; a continuous drag ended.
    bool deactivated = false;
    // A click/selection changed the value; the caller commits without waiting for an
    // activation lifetime (checkbox, combo).
    bool discrete = false;
};

// Lane mask of the values that actually differ between the pre-draw copy and the
// scratch buffer. A mixed vector edit writes only these lanes, so the lanes the targets
// already disagree on stay mixed instead of collapsing to the active row's value.
inline u32 changed_lane_mask(const PropertyInfo& property, const void* before,
                             const void* after) {
    const u32 size = property_value_size(property.kind);
    const u32 lanes = property_lane_count(property.kind);
    u32 mask = 0;
    if (size == 0) {
        return 0;
    }
    if (lanes > 1) {
        for (u32 lane = 0; lane < lanes; ++lane) {
            const auto* a = static_cast<const std::byte*>(before) + lane * 4u;
            const auto* b = static_cast<const std::byte*>(after) + lane * 4u;
            if (std::memcmp(a, b, 4u) != 0) {
                mask |= 1u << lane;
            }
        }
        return mask;
    }
    if (std::memcmp(before, after, size) != 0) {
        mask = 1u;
    }
    return mask;
}

inline ValueEditResult draw_float_lanes(const PropertyInfo& property, f32* values, u32 lanes,
                                        u32 mixed_axes, const char* labels, f32 min_value,
                                        f32 max_value) {
    ValueEditResult result;
    const f32 spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const f32 available = ImGui::GetContentRegionAvail().x;
    const f32 width = std::max(40.0f, (available - spacing * static_cast<f32>(lanes - 1)) /
                                            static_cast<f32>(lanes));
    const f32 speed = property.step > 0.0f ? property.step : 0.01f;
    for (u32 lane = 0; lane < lanes; ++lane) {
        if (lane != 0) {
            ImGui::SameLine(0.0f, spacing);
        }
        ImGui::SetNextItemWidth(width);
        ImGui::PushID(static_cast<int>(lane));
        char format[32] = {};
        if ((mixed_axes & (1u << lane)) != 0u) {
            std::snprintf(format, sizeof(format), "%c —", labels[lane]);
        } else {
            std::snprintf(format, sizeof(format), "%c %%.2f", labels[lane]);
        }
        result.changed |= ImGui::DragFloat("##lane", &values[lane], speed, min_value, max_value,
                                           format);
        result.deactivated |= ImGui::IsItemDeactivated();
        ImGui::PopID();
    }
    return result;
}

// Draws one property control against a scratch copy of the value. Mixed scalars and
// mixed vector lanes render an em dash as the drag format; editing any lane writes the
// whole value through the caller's transaction, so uniform lanes are no-ops.
inline ValueEditResult draw_property_control(const ReflectedComponentInfo& component_info,
                                             const PropertyInfo& property, void* value,
                                             bool mixed, u32 mixed_axes, EditorScene* scene) {
    ValueEditResult result;
    if (component_info.type == type_id<RenderableComponent>() && property.name == "Mesh") {
        auto* mesh = static_cast<u32*>(value);
        const u32 count = scene != nullptr ? scene->mesh_count() : 0;
        if (count == 0) {
            *mesh = 0;
            ImGui::TextDisabled("<no meshes>");
            return result;
        }
        if (*mesh >= count) {
            *mesh = count - 1;
            result.changed = true;
        }
        const char* preview = mixed ? "—" : scene->mesh_name(*mesh);
        if (ImGui::BeginCombo("##value", preview)) {
            for (u32 index = 0; index < count; ++index) {
                const bool selected = index == *mesh;
                if (ImGui::Selectable(scene->mesh_name(index), selected)) {
                    *mesh = index;
                    result.changed = true;
                    result.discrete = true;
                }
            }
            ImGui::EndCombo();
        }
        return result;
    }
    if (component_info.type == type_id<RenderableComponent>() && property.name == "Material") {
        auto* material = static_cast<u32*>(value);
        *material = 0;
        if (ImGui::BeginCombo("##value", mixed ? "—" : "0 (Default)")) {
            if (ImGui::Selectable("0 (Default)", true)) {
                result.changed = true;
                result.discrete = true;
            }
            ImGui::EndCombo();
        }
        return result;
    }
    switch (property.kind) {
    case PropertyKind::Bool: {
        auto* flag = static_cast<bool*>(value);
        if (mixed) {
            if (ImGui::Button("—##value")) {
                *flag = true;
                result.changed = true;
                result.discrete = true;
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                *flag = false;
                result.changed = true;
                result.discrete = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                ImGui::SetTooltip("Mixed: click sets true, right-click sets false");
            }
            return result;
        }
        result.changed = ImGui::Checkbox("##value", flag);
        result.deactivated = ImGui::IsItemDeactivated();
        return result;
    }
    case PropertyKind::I32: {
        auto* number = static_cast<i32*>(value);
        const i32 minimum = static_cast<i32>(property.min_value);
        const i32 maximum = static_cast<i32>(property.max_value);
        result.changed = ImGui::DragInt("##value", number, std::max(property.step, 0.1f),
                                        maximum > minimum ? minimum : 0,
                                        maximum > minimum ? maximum : 0, mixed ? "—" : "%d");
        result.deactivated = ImGui::IsItemDeactivated();
        return result;
    }
    case PropertyKind::U32: {
        auto* number = static_cast<u32*>(value);
        const u32 minimum = static_cast<u32>(std::max(0.0f, property.min_value));
        const u32 maximum = static_cast<u32>(std::max(0.0f, property.max_value));
        result.changed = ImGui::DragScalar("##value", ImGuiDataType_U32, number,
                                           std::max(property.step, 0.1f),
                                           maximum > minimum ? &minimum : nullptr,
                                           maximum > minimum ? &maximum : nullptr,
                                           mixed ? "—" : "%u");
        result.deactivated = ImGui::IsItemDeactivated();
        return result;
    }
    case PropertyKind::F32: {
        auto* number = static_cast<f32*>(value);
        const bool bounded = property.max_value > property.min_value;
        result.changed = ImGui::DragFloat("##value", number,
                                          property.step > 0.0f ? property.step : 0.01f,
                                          bounded ? property.min_value : 0.0f,
                                          bounded ? property.max_value : 0.0f,
                                          mixed ? "—" : "%.2f");
        result.deactivated = ImGui::IsItemDeactivated();
        return result;
    }
    case PropertyKind::Vec2:
        result = draw_float_lanes(property, static_cast<f32*>(value), 2, mixed_axes, "XY",
                                  0.0f, 0.0f);
        return result;
    case PropertyKind::Vec3:
        result = draw_float_lanes(property, static_cast<f32*>(value), 3, mixed_axes, "XYZ",
                                  0.0f, 0.0f);
        return result;
    case PropertyKind::Vec4:
        result = draw_float_lanes(property, static_cast<f32*>(value), 4, mixed_axes, "XYZW",
                                  0.0f, 0.0f);
        return result;
    case PropertyKind::Quat: {
        auto* values = static_cast<f32*>(value);
        result = draw_float_lanes(property, values, 4, mixed_axes, "XYZW", 0.0f, 0.0f);
        if (result.changed) {
            const f32 length = std::sqrt(values[0] * values[0] + values[1] * values[1] +
                                         values[2] * values[2] + values[3] * values[3]);
            if (length > 1.0e-6f) {
                values[0] /= length;
                values[1] /= length;
                values[2] /= length;
                values[3] /= length;
            }
        }
        return result;
    }
    case PropertyKind::ColorSrgb: {
        auto* values = static_cast<f32*>(value);
        if (!mixed && mixed_axes == 0u) {
            result.changed = ImGui::ColorEdit4("##value", values,
                                               ImGuiColorEditFlags_Float |
                                                   ImGuiColorEditFlags_DisplayRGB);
            result.deactivated = ImGui::IsItemDeactivated();
            return result;
        }
        result = draw_float_lanes(property, values, 4, mixed_axes != 0u ? mixed_axes : 0xFu,
                                  "RGBA", 0.0f, 1.0f);
        return result;
    }
    case PropertyKind::Enum: {
        auto* number = static_cast<u32*>(value);
        if (property.enum_names == nullptr || property.enum_count == 0) {
            ImGui::TextDisabled("Enum (no names)");
            return result;
        }
        const char* preview = mixed ? "—"
                                    : (property.enum_names[*number < property.enum_count ? *number
                                                                                        : 0])
                                          .data();
        if (ImGui::BeginCombo("##value", preview)) {
            for (u32 index = 0; index < property.enum_count; ++index) {
                const bool selected = *number == index;
                if (ImGui::Selectable(property.enum_names[index].data(), selected)) {
                    *number = index;
                    result.changed = true;
                    result.discrete = true;
                }
            }
            ImGui::EndCombo();
        }
        return result;
    }
    case PropertyKind::String:
        ImGui::TextDisabled("String");
        return result;
    }

    return result;
}

} // namespace whale::editor::detail
