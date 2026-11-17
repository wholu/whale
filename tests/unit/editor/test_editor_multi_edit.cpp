#include "whale/editor/EditorComponents.h"
#include "whale/editor/MultiEdit.h"
#include "whale/editor/PropertyMatrix.h"
#include "whale/editor/UndoStack.h"
#include "whale/editor/reflect/Property.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/RenderPacket.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

void reset_reflection() {
    TypeRegistry& types = TypeRegistry::instance();
    types.clear();
    register_builtin_reflection(types);
}

const ReflectedComponentInfo& component_for(ComponentTypeId type) {
    const ReflectedComponentInfo* info = TypeRegistry::instance().component(type);
    if (info == nullptr) {
        test::report_failure("component_for: missing component", __FILE__, __LINE__);
        static const ReflectedComponentInfo empty{};
        return empty;
    }
    return *info;
}

const PropertyInfo& property_named(const TypeInfo& type, const char* name) {
    for (const PropertyInfo& property : type.properties) {
        if (property.name == name) {
            return property;
        }
    }
    test::report_failure("property_named: missing property", __FILE__, __LINE__);
    static const PropertyInfo missing{};
    return missing;
}

Entity make_entity(Scene& scene, const char* name, const Vec3& position, const Vec4& color) {
    const Entity entity = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(entity, NameComponent{name});
    scene.registry().emplace<RenderableComponent>(entity);
    EditorMaterialComponent material;
    material.base_color = color;
    scene.registry().emplace<EditorMaterialComponent>(entity, material);
    scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    return entity;
}

u32 candidate_index(const PropertyMatrix& matrix, const char* name) {
    for (u32 index = 0; index < matrix.candidate_count(); ++index) {
        if (matrix.candidate(index).name == name) {
            return index;
        }
    }
    return PropertyMatrix::kInvalidRow;
}

u32 row_index_for(const PropertyMatrix& matrix, const char* name) {
    for (u32 index = 0; index < matrix.row_count(); ++index) {
        if (matrix.row(index).name == name) {
            return index;
        }
    }
    return PropertyMatrix::kInvalidRow;
}

} // namespace

TEST_CASE(editor_multi_edit_common_components_intersect) {
    reset_reflection();
    Scene scene;
    const Entity a = make_entity(scene, "A", {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f});
    const Entity b = make_entity(scene, "B", {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    const Entity c = scene.create_with_transform();
    scene.registry().emplace<NameComponent>(c, NameComponent{"C"});
    scene.registry().emplace<EditorMaterialComponent>(c);

    const std::vector<Entity> selection{a, b, c};
    const std::vector<const ReflectedComponentInfo*> common =
        common_components(scene.registry(), selection);

    bool has_transform = false;
    bool has_name = false;
    bool has_material = false;
    bool has_renderable = false;
    for (const ReflectedComponentInfo* info : common) {
        has_transform |= info->type == type_id<TransformComponent>();
        has_name |= info->type == type_id<NameComponent>();
        has_material |= info->type == type_id<EditorMaterialComponent>();
        has_renderable |= info->type == type_id<RenderableComponent>();
    }
    CHECK(has_transform);
    CHECK(has_name);
    CHECK(has_material);
    // C is not renderable, so the intersection excludes it.
    CHECK(!has_renderable);
    REQUIRE(!common.empty());
    CHECK(common.front()->type == type_id<TransformComponent>());

    const std::vector<Entity> pair{a, b};
    const std::vector<const ReflectedComponentInfo*> pair_common =
        common_components(scene.registry(), pair);
    CHECK(std::any_of(pair_common.begin(), pair_common.end(),
                      [](const ReflectedComponentInfo* info) {
                          return info->type == type_id<RenderableComponent>();
                      }));

    const std::vector<Entity> empty;
    CHECK(common_components(scene.registry(), empty).empty());
}

TEST_CASE(editor_multi_edit_mixed_states_and_axes) {
    reset_reflection();
    Scene scene;
    const Entity a = make_entity(scene, "A", {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f});
    const Entity b = make_entity(scene, "B", {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    const Entity c = make_entity(scene, "C", {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 1.0f});
    const std::vector<Entity> selection{a, b, c};

    const ReflectedComponentInfo& transform = component_for(type_id<TransformComponent>());
    MultiEditSet transform_set = MultiEditSet::bind(scene.registry(), selection, transform);
    REQUIRE(transform_set.size() == 3);

    const TypeInfo& transform_type = *transform.type_info;
    const PropertyCompare position = transform_set.compare(property_named(transform_type, "Position"));
    CHECK(position.supported);
    CHECK(position.editable);
    CHECK(!position.uniform);
    // Only X differs; Y and Z are all zero.
    CHECK(position.mixed_axes == 0x1u);

    const PropertyCompare rotation =
        transform_set.compare(property_named(transform_type, "Rotation"));
    CHECK(rotation.uniform);
    CHECK(rotation.mixed_axes == 0u);

    const ReflectedComponentInfo& material = component_for(type_id<EditorMaterialComponent>());
    MultiEditSet material_set = MultiEditSet::bind(scene.registry(), selection, material);
    REQUIRE(material_set.size() == 3);
    const TypeInfo& material_type = *material.type_info;
    const PropertyCompare color =
        material_set.compare(property_named(material_type, "Base Color"));
    CHECK(!color.uniform);
    // R, G, and B differ; alpha is 1 on every target.
    CHECK(color.mixed_axes == 0x7u);
    CHECK(color.uniform == false);

    const PropertyCompare metallic = material_set.compare(property_named(material_type, "Metallic"));
    CHECK(metallic.uniform);

    const ReflectedComponentInfo& renderable = component_for(type_id<RenderableComponent>());
    MultiEditSet renderable_set = MultiEditSet::bind(scene.registry(), selection, renderable);
    const TypeInfo& renderable_type = *renderable.type_info;
    const PropertyCompare flags = renderable_set.compare(property_named(renderable_type, "Flags"));
    CHECK(flags.supported);
    CHECK(flags.uniform);
    // Flags is PropertyReadOnly and must never be written by a batch edit.
    CHECK(!flags.editable);

    const ReflectedComponentInfo& name = component_for(type_id<NameComponent>());
    MultiEditSet name_set = MultiEditSet::bind(scene.registry(), selection, name);
    const PropertyCompare string_state = name_set.compare(property_named(*name.type_info, "Name"));
    CHECK(!string_state.supported);
    CHECK(!string_state.editable);
}

TEST_CASE(editor_multi_edit_batch_apply_is_one_undo) {
    reset_reflection();
    Scene scene;
    std::vector<Entity> entities;
    entities.reserve(100);
    for (u32 index = 0; index < 100; ++index) {
        const Entity entity = scene.create_with_transform();
        EditorMaterialComponent material;
        material.roughness = static_cast<f32>(index) / 100.0f;
        scene.registry().emplace<EditorMaterialComponent>(entity, material);
        entities.push_back(entity);
    }

    const ReflectedComponentInfo& material = component_for(type_id<EditorMaterialComponent>());
    const PropertyInfo& roughness = property_named(*material.type_info, "Roughness");
    std::vector<f32> original;
    original.reserve(entities.size());
    for (Entity entity : entities) {
        original.push_back(scene.registry().get<EditorMaterialComponent>(entity).roughness);
    }

    MultiEditSet set = MultiEditSet::bind(scene.registry(), entities, material);
    REQUIRE(set.size() == 100);

    UndoStack undo;
    MultiEditTransaction transaction;
    REQUIRE(transaction.begin(set));
    CHECK(transaction.target_count() == 100);
    const f32 replacement = 0.755f;
    CHECK(transaction.write_all(roughness, &replacement) == 100);
    CHECK(undo.undo_size() == 0);
    REQUIRE(transaction.commit(undo, "Roughness"));
    CHECK(undo.undo_size() == 1);
    CHECK(undo.undo_name() == "Set Roughness on 100 entities");

    for (Entity entity : entities) {
        CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(entity).roughness, replacement,
                   1.0e-6f);
    }

    REQUIRE(undo.undo());
    for (usize index = 0; index < entities.size(); ++index) {
        CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(entities[index]).roughness,
                   original[index], 1.0e-6f);
    }

    REQUIRE(undo.redo());
    for (Entity entity : entities) {
        CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(entity).roughness, replacement,
                   1.0e-6f);
    }
}

TEST_CASE(editor_multi_edit_transaction_noop_and_cancel) {
    reset_reflection();
    Scene scene;
    const Entity a = make_entity(scene, "A", {}, {0.2f, 0.2f, 0.2f, 1.0f});
    const Entity b = make_entity(scene, "B", {1.0f, 0.0f, 0.0f}, {0.4f, 0.4f, 0.4f, 1.0f});
    const std::vector<Entity> selection{a, b};
    const ReflectedComponentInfo& material = component_for(type_id<EditorMaterialComponent>());
    const PropertyInfo& roughness = property_named(*material.type_info, "Roughness");
    MultiEditSet set = MultiEditSet::bind(scene.registry(), selection, material);
    REQUIRE(set.size() == 2);

    UndoStack undo;
    MultiEditTransaction noop;
    REQUIRE(noop.begin(set));
    CHECK(!noop.commit(undo, "Roughness"));
    CHECK(undo.undo_size() == 0);

    MultiEditTransaction cancelled;
    REQUIRE(cancelled.begin(set));
    const f32 changed = 0.9f;
    CHECK(cancelled.write_all(roughness, &changed) == 2);
    cancelled.cancel();
    CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(a).roughness, 0.45f, 1.0e-6f);
    CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(b).roughness, 0.45f, 1.0e-6f);
    CHECK(undo.undo_size() == 0);
}

TEST_CASE(editor_multi_edit_lane_write_preserves_mixed_axes) {
    reset_reflection();
    Scene scene;
    const Entity a = make_entity(scene, "A", {1.0f, 2.0f, 3.0f}, {});
    const Entity b = make_entity(scene, "B", {4.0f, 5.0f, 6.0f}, {});
    const Entity c = make_entity(scene, "C", {7.0f, 8.0f, 9.0f}, {});
    const std::vector<Entity> selection{a, b, c};
    const ReflectedComponentInfo& transform = component_for(type_id<TransformComponent>());
    const PropertyInfo& position = property_named(*transform.type_info, "Position");
    MultiEditSet set = MultiEditSet::bind(scene.registry(), selection, transform);
    REQUIRE(set.size() == 3);

    const PropertyCompare before = set.compare(position);
    CHECK(before.mixed_axes == 0x7u);

    MultiEditTransaction transaction;
    REQUIRE(transaction.begin(set));
    Vec3 scratch{10.0f, 5.0f, 6.0f}; // source B with only X changed
    CHECK(transaction.write_lanes(position, 0x1u, &scratch) == 3);

    const Vec3& pa = scene.registry().get<TransformComponent>(a).local.position;
    const Vec3& pb = scene.registry().get<TransformComponent>(b).local.position;
    const Vec3& pc = scene.registry().get<TransformComponent>(c).local.position;
    CHECK_NEAR(pa.x, 10.0f, 1.0e-6f);
    CHECK_NEAR(pb.x, 10.0f, 1.0e-6f);
    CHECK_NEAR(pc.x, 10.0f, 1.0e-6f);
    CHECK_NEAR(pa.y, 2.0f, 1.0e-6f);
    CHECK_NEAR(pb.y, 5.0f, 1.0e-6f);
    CHECK_NEAR(pc.y, 8.0f, 1.0e-6f);
    CHECK_NEAR(pa.z, 3.0f, 1.0e-6f);
    CHECK_NEAR(pb.z, 6.0f, 1.0e-6f);
    CHECK_NEAR(pc.z, 9.0f, 1.0e-6f);

    // Y and Z still disagree, so the live set remains mixed on those lanes only.
    CHECK(set.compare(position).mixed_axes == 0x6u);

    UndoStack undo;
    REQUIRE(transaction.commit(undo, "Position"));
    REQUIRE(undo.undo());
    CHECK_NEAR(scene.registry().get<TransformComponent>(a).local.position.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(scene.registry().get<TransformComponent>(b).local.position.x, 4.0f, 1.0e-6f);
    CHECK_NEAR(scene.registry().get<TransformComponent>(c).local.position.x, 7.0f, 1.0e-6f);
    CHECK_NEAR(scene.registry().get<TransformComponent>(c).local.position.y, 8.0f, 1.0e-6f);
}

TEST_CASE(editor_multi_edit_value_sizes_are_explicit) {
    CHECK(property_value_size(PropertyKind::Bool) == 1);
    CHECK(property_value_size(PropertyKind::F32) == 4);
    CHECK(property_value_size(PropertyKind::Vec2) == 8);
    CHECK(property_value_size(PropertyKind::Vec3) == 12);
    CHECK(property_value_size(PropertyKind::Vec4) == 16);
    CHECK(property_value_size(PropertyKind::Quat) == 16);
    CHECK(property_value_size(PropertyKind::ColorSrgb) == 16);
    CHECK(property_value_size(PropertyKind::String) == 0);
    CHECK(!property_is_trivially_copyable(PropertyKind::String));
    CHECK(property_lane_count(PropertyKind::Vec3) == 3);
    CHECK(property_lane_count(PropertyKind::Quat) == 4);
    CHECK(std::strcmp(property_kind_name(PropertyKind::Vec3), "Vec3") == 0);
}

TEST_CASE(editor_property_matrix_rows_columns_and_filters) {
    reset_reflection();
    Scene scene;
    make_entity(scene, "Box A", {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f});
    make_entity(scene, "Box B", {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    make_entity(scene, "Sphere", {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 1.0f});
    const std::vector<Entity> selection = {
        scene.registry().entities()[0], scene.registry().entities()[1],
        scene.registry().entities()[2]};

    const PropertyMatrix matrix =
        PropertyMatrix::build(scene.registry(), selection, type_id<EditorMaterialComponent>());
    REQUIRE(matrix.valid());
    CHECK(matrix.editable());
    CHECK(matrix.row_count() == 3);
    CHECK(matrix.candidate_count() == 4);
    // Stable name order, not entity order.
    CHECK(matrix.row(0).name == "Box A");
    CHECK(matrix.row(1).name == "Box B");
    CHECK(matrix.row(2).name == "Sphere");

    // The differing columns are pinned first; Base Color always differs here.
    const u32 color = candidate_index(matrix, "Base Color");
    REQUIRE(color != PropertyMatrix::kInvalidRow);
    CHECK(matrix.pinned(color));
    CHECK(matrix.column_mixed(color));
    CHECK(!matrix.visible_columns().empty());

    // Column filter narrows pinned columns by label or category.
    PropertyMatrix filtered = matrix;
    const u32 roughness = candidate_index(filtered, "Roughness");
    REQUIRE(roughness != PropertyMatrix::kInvalidRow);
    filtered.toggle_pinned(roughness);
    filtered.set_column_filter("Roughness");
    bool saw_roughness = false;
    for (u32 column : filtered.visible_columns()) {
        saw_roughness |= filtered.candidate(column).name == "Roughness";
        CHECK(filtered.candidate(column).name == "Roughness" ||
              filtered.candidate(column).category == "Roughness");
    }
    CHECK(saw_roughness);

    // Row filter keeps only the two boxes; shift-range skips the hidden Sphere.
    PropertyMatrix rows = matrix;
    rows.set_row_filter("Box");
    CHECK(rows.visible_count() == 2);
    const std::vector<u32> visible = rows.visible_rows();
    REQUIRE(visible.size() == 2);
    rows.clear_selection();
    rows.select_row(visible[0], false, false);
    rows.select_row(visible[1], false, true);
    CHECK(rows.selected_rows().size() == 2);
    CHECK(rows.selected_entities().size() == 2);

    rows.clear_selection();
    CHECK(rows.selected_rows().empty());
    rows.select_all_visible();
    CHECK(rows.selected_rows().size() == 2);
}

TEST_CASE(editor_property_matrix_cell_edit_is_one_undo_for_selected_rows) {
    reset_reflection();
    Scene scene;
    make_entity(scene, "Box A", {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f});
    make_entity(scene, "Box B", {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    make_entity(scene, "Sphere", {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 1.0f});
    const std::vector<Entity> selection = {
        scene.registry().entities()[0], scene.registry().entities()[1],
        scene.registry().entities()[2]};

    PropertyMatrix matrix =
        PropertyMatrix::build(scene.registry(), selection, type_id<EditorMaterialComponent>());
    REQUIRE(matrix.valid());
    REQUIRE(matrix.editable());
    const u32 color_column = candidate_index(matrix, "Base Color");
    REQUIRE(color_column != PropertyMatrix::kInvalidRow);
    const u32 row = row_index_for(matrix, "Box A");
    REQUIRE(row != PropertyMatrix::kInvalidRow);

    std::array<Vec4, 3> originals{};
    for (u32 index = 0; index < selection.size(); ++index) {
        originals[index] = scene.registry().get<EditorMaterialComponent>(selection[index]).base_color;
    }

    UndoStack undo;
    REQUIRE(matrix.begin_cell_edit(row, color_column));
    CHECK(matrix.editing());
    CHECK(matrix.edit_target_count() == 3); // every row is selected by default
    const Vec4 replacement{0.5f, 0.25f, 0.1f, 1.0f};
    CHECK(matrix.write_cell_value(matrix.candidate(color_column), &replacement) == 3);
    CHECK(undo.undo_size() == 0);
    REQUIRE(matrix.finish_cell_edit(undo));
    CHECK(!matrix.editing());
    CHECK(undo.undo_size() == 1);
    CHECK(undo.undo_name() == "Set Base Color on 3 entities");

    for (Entity entity : selection) {
        const Vec4& value = scene.registry().get<EditorMaterialComponent>(entity).base_color;
        CHECK_NEAR(value.x, replacement.x, 1.0e-6f);
        CHECK_NEAR(value.y, replacement.y, 1.0e-6f);
        CHECK_NEAR(value.z, replacement.z, 1.0e-6f);
    }

    REQUIRE(undo.undo());
    for (u32 index = 0; index < selection.size(); ++index) {
        const Vec4& value = scene.registry().get<EditorMaterialComponent>(selection[index]).base_color;
        CHECK_NEAR(value.x, originals[index].x, 1.0e-6f);
        CHECK_NEAR(value.y, originals[index].y, 1.0e-6f);
        CHECK_NEAR(value.z, originals[index].z, 1.0e-6f);
    }
    REQUIRE(undo.redo());
    for (Entity entity : selection) {
        CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(entity).base_color.x,
                   replacement.x, 1.0e-6f);
    }
}

TEST_CASE(editor_property_matrix_unselected_row_edits_only_itself) {
    reset_reflection();
    Scene scene;
    make_entity(scene, "Box A", {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f});
    make_entity(scene, "Box B", {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    const std::vector<Entity> selection = {scene.registry().entities()[0],
                                           scene.registry().entities()[1]};
    PropertyMatrix matrix =
        PropertyMatrix::build(scene.registry(), selection, type_id<EditorMaterialComponent>());
    REQUIRE(matrix.valid());
    const u32 color_column = candidate_index(matrix, "Base Color");
    const u32 row = row_index_for(matrix, "Box B");
    REQUIRE(color_column != PropertyMatrix::kInvalidRow);
    REQUIRE(row != PropertyMatrix::kInvalidRow);

    matrix.clear_selection();
    UndoStack undo;
    REQUIRE(matrix.begin_cell_edit(row, color_column));
    CHECK(matrix.edit_target_count() == 1);
    const Vec4 replacement{0.9f, 0.9f, 0.9f, 1.0f};
    CHECK(matrix.write_cell_value(matrix.candidate(color_column), &replacement) == 1);
    REQUIRE(matrix.finish_cell_edit(undo));

    const Entity a = matrix.row(row_index_for(matrix, "Box A")).entity;
    const Entity b = matrix.row(row).entity;
    CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(a).base_color.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(scene.registry().get<EditorMaterialComponent>(b).base_color.x, 0.9f, 1.0e-6f);
}

TEST_CASE(editor_property_matrix_mixed_component_selection_is_read_only) {
    reset_reflection();
    Scene scene;
    const Entity a = make_entity(scene, "A", {}, {});
    const Entity b = make_entity(scene, "B", {1.0f, 0.0f, 0.0f}, {});
    const Entity c = scene.create_with_transform(); // no EditorMaterialComponent
    scene.registry().emplace<NameComponent>(c, NameComponent{"C"});
    const std::vector<Entity> selection{a, b, c};

    const PropertyMatrix matrix =
        PropertyMatrix::build(scene.registry(), selection, type_id<EditorMaterialComponent>());
    CHECK(matrix.valid());
    CHECK(!matrix.editable());
    CHECK(!matrix.readonly_reason().empty());
    CHECK(matrix.readonly_reason().find("lack") != std::string::npos);
    CHECK(matrix.row_count() == 3);
    CHECK(matrix.row(row_index_for(matrix, "C")).has_component == false);

    PropertyMatrix writable = matrix;
    CHECK(!writable.begin_cell_edit(0, 0));
    CHECK(!writable.editing());
}

TEST_CASE(editor_property_matrix_no_common_component) {
    reset_reflection();
    Scene scene;
    const Entity a = scene.create_with_transform();
    const Entity b = scene.create(); // no transform
    const std::vector<Entity> selection{a, b};
    const PropertyMatrix matrix = PropertyMatrix::build(scene.registry(), selection);
    CHECK(!matrix.valid());
    CHECK(!matrix.editable());
    CHECK(matrix.readonly_reason().find("common component") != std::string::npos);
}
