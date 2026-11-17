#include "whale/editor/EditorContext.h"

#include "whale/core/Log.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/EditorScene.h"
#include "whale/editor/Prefab.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <string>
#include <vector>

namespace whale::editor {
namespace {

constexpr char kEntityPayloadType[] = "WHALE_ENTITY";

const char* entity_label(EditorContext& context, Entity entity) {
    const NameComponent* name = context.scene.registry().try_get<NameComponent>(entity);
    if (name != nullptr && !name->name.empty()) {
        return name->name.c_str();
    }
    return "<unnamed>";
}

std::vector<Entity> sorted_children(EditorContext& context, Entity parent) {
    std::vector<Entity> children;
    for (Entity child = context.scene.hierarchy().first_child(parent); child != kInvalidEntity;
         child = context.scene.hierarchy().next_sibling(child)) {
        children.push_back(child);
    }
    std::sort(children.begin(), children.end(), [&context](Entity a, Entity b) {
        return std::strcmp(entity_label(context, a), entity_label(context, b)) < 0;
    });
    return children;
}

// Opt-in funnel adapter. A host must call set_entity_duplicate_guard(true) before
// any veto is consulted, so legacy hosts keep the byte-identical original flow.
bool duplication_allowed(EditorContext& context, Entity source, std::string* reason) {
    if (!entity_duplicate_guard_enabled()) {
        return true;
    }
    DuplicateGuardOptions options;
    options.enabled = true;
    // Whale has no read-only package; the panel supplies no predicate. Hosts that do
    // model read-only state can pass one directly to can_duplicate_entity().
    if (context.prefabs != nullptr) {
        return can_duplicate_entity(context.scene, *context.prefabs, source, reason, options);
    }
    if (PrefabScene* configured = entity_duplicate_guard_scene()) {
        return can_duplicate_entity(context.scene, *configured, source, reason, options);
    }
    // Headless hosts may enable the gate without a prefab ledger; an empty one still
    // applies the invalid/root checks.
    const PrefabScene empty(context.scene);
    return can_duplicate_entity(context.scene, empty, source, reason, options);
}

Entity duplicate_entity(EditorContext& context, Entity source) {
    // Defense in depth: a caller that skips duplicate_selected's pre-history veto
    // still cannot create an entity from a refused source.
    std::string reason;
    if (!duplication_allowed(context, source, &reason)) {
        return kInvalidEntity;
    }
    // Copy logic lives in SceneEdit.cpp so panels and headless tests share it.
    return duplicate_entity_basic(context.scene, source, " Copy");
}

class HierarchyPanel final : public Panel {
public:
    const char* name() const override { return hierarchy_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.hierarchy) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.hierarchy)) {
            ImGui::End();
            return;
        }

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 3.0f));
        if (ImGui::Button("Create")) {
            create_entity(context);
        }
        ImGui::SameLine();
        const bool has_active = context.selection.active() != kInvalidEntity;
        ImGui::BeginDisabled(!has_active);
        if (ImGui::Button("Clone") && has_active) {
            duplicate_selected(context);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Duplicate the selected entity");
        }
        ImGui::SetCursorPosX(8.0f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFrameHeightWithSpacing());
        if (ImGui::Button("Delete", ImVec2(-FLT_MIN, 0.0f)) && has_active) {
            context.request_delete(context.selection.active());
        }
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
        ImGui::Separator();

        if (ImGui::BeginChild("##hierarchy_tree", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
            std::vector<Entity> roots;
            for (Entity entity : context.scene.registry().entities()) {
                if (context.scene.hierarchy().parent(entity) == kInvalidEntity) {
                    roots.push_back(entity);
                }
            }
            std::sort(roots.begin(), roots.end(), [&context](Entity a, Entity b) {
                return std::strcmp(entity_label(context, a), entity_label(context, b)) < 0;
            });
            for (Entity root : roots) {
                draw_node(context, root);
            }
        }
        ImGui::EndChild();
        ImGui::End();
    }

private:
    void create_entity(EditorContext& context) {
        context.history.begin("Create Entity");
        const Entity entity = context.editor_scene.create_entity(
            "Entity", {0.0f, 0.75f, 0.0f}, 1, {0.55f, 0.62f, 0.78f, 1.0f});
        if (entity == kInvalidEntity) {
            context.history.cancel();
            return;
        }
        (void)context.history.commit();
        context.document.mark_dirty();
        context.selection.set(entity);
        context.status = "Created entity";
    }

    void duplicate_selected(EditorContext& context) {
        // Veto BEFORE any history, dirty, selection, or status work: a refusal is a
        // true no-op. The guard is only consulted when the host opted in.
        std::string reason;
        if (!duplication_allowed(context, context.selection.active(), &reason)) {
            return;
        }
        context.history.begin("Duplicate Entity");
        const Entity created = duplicate_entity(context, context.selection.active());
        if (created == kInvalidEntity) {
            context.history.cancel();
            return;
        }
        (void)context.history.commit();
        context.document.mark_dirty();
        context.selection.set(created);
        context.status = "Duplicated entity";
    }

    void draw_node(EditorContext& context, Entity entity) {
        ImGui::PushID(static_cast<int>(entity));
        const std::vector<Entity> children = sorted_children(context, entity);
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
        if (context.selection.contains(entity)) {
            flags |= ImGuiTreeNodeFlags_Selected;
        }
        if (children.empty()) {
            flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        }

        const bool open = ImGui::TreeNodeEx("entity", flags, "%s", entity_label(context, entity));

        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
            const ImGuiIO& io = ImGui::GetIO();
            if (io.KeyCtrl) {
                context.selection.toggle(entity);
            } else if (io.KeyShift) {
                context.selection.add(entity);
            } else {
                context.selection.set(entity);
            }
        }

        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(kEntityPayloadType, &entity, sizeof(entity));
            ImGui::TextUnformatted(entity_label(context, entity));
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kEntityPayloadType)) {
                Entity child = kInvalidEntity;
                std::memcpy(&child, payload->Data, sizeof(child));
                if (child != entity) {
                    context.history.begin("Reparent Entity");
                    if (context.scene.set_parent_preserve_world(child, entity)) {
                        if (context.history.commit()) {
                            context.document.mark_dirty();
                            context.status = "Reparented entity";
                        }
                        WHALE_LOG_INFO("editor", "reparented entity {} under {}", child, entity);
                    } else {
                        context.history.cancel();
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        if (ImGui::BeginPopupContextItem("##context")) {
            if (ImGui::MenuItem("Duplicate")) {
                context.selection.set(entity);
                duplicate_selected(context);
            }
            if (ImGui::MenuItem("Delete")) {
                context.request_delete(entity);
            }
            if (context.prefabs != nullptr && context.prefabs->is_instance_root(entity) &&
                context.request_unpack_prefab &&
                ImGui::MenuItem("Unpack Prefab")) {
                context.request_unpack_prefab(entity);
            }
            if (ImGui::MenuItem("Detach from parent",
                                nullptr, false,
                                context.scene.hierarchy().parent(entity) != kInvalidEntity)) {
                context.history.begin("Detach Entity");
                if (context.scene.detach(entity) && context.history.commit()) {
                    context.document.mark_dirty();
                    context.status = "Detached entity";
                } else {
                    context.history.cancel();
                }
            }
            ImGui::EndPopup();
        }

        if (open) {
            for (Entity child : children) {
                draw_node(context, child);
            }
            if (!(flags & ImGuiTreeNodeFlags_NoTreePushOnOpen)) {
                ImGui::TreePop();
            }
        }
        ImGui::PopID();
    }
};

} // namespace

std::unique_ptr<Panel> make_hierarchy_panel() {
    return std::make_unique<HierarchyPanel>();
}

} // namespace whale::editor