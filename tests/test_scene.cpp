#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/Vec.h"
#include "whale/scene/BinaryStream.h"
#include "whale/scene/CommandBuffer.h"
#include "whale/scene/Components.h"
#include "whale/scene/Entity.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "whale/scene/SystemScheduler.h"
#include "whale/scene/TransformSystem.h"
#include "whale/scene/View.h"
#include "test_framework.h"

#include <cmath>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

using namespace whale;

namespace {

struct PositionComponent {
    f32 x = 0.0f;
    f32 y = 0.0f;
};

struct VelocityComponent {
    f32 x = 0.0f;
};

struct LabelComponent {
    int value = 0;
};

struct MarkerTag {};

struct AccessComponentA {};
struct AccessComponentB {};

struct LinkComponent {
    Entity target = kInvalidEntity;
};

void save_link(const void* value, BinaryWriter& writer, const ComponentWriteContext& context) {
    const auto& link = *static_cast<const LinkComponent*>(value);
    writer.write_u32(link.target == kInvalidEntity ? kInvalidSerialEntity
                                                   : context.to_serial(link.target));
}

bool load_link(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext& context) {
    if (payload_size != 4) {
        return false;
    }
    u32 serial_id = 0;
    if (!reader.read_u32(serial_id) || !reader.at_end()) {
        return false;
    }
    static_cast<LinkComponent*>(value)->target = context.from_serial(serial_id);
    return true;
}

bool near(f32 a, f32 b, f32 epsilon = 1.0e-4f) {
    return std::fabs(a - b) <= epsilon;
}

Entity find_by_name(Scene& scene, std::string_view name) {
    auto* pool = scene.registry().pool<NameComponent>();
    if (pool == nullptr) {
        return kInvalidEntity;
    }
    for (usize slot = 0; slot < pool->size(); ++slot) {
        const Entity entity = pool->entity_at(slot);
        if (pool->get(entity).name == name) {
            return entity;
        }
    }
    return kInvalidEntity;
}

void set_translation(Scene& scene, Entity entity, f32 x, f32 y, f32 z) {
    Transform local = scene.registry().get<TransformComponent>(entity).local;
    local.position = Vec3{x, y, z};
    scene.transforms().set_local(entity, local);
}

} // namespace

TEST_CASE(scene_entity_lifecycle_and_stale_handles) {
    Registry registry;
    const Entity first = registry.create();
    REQUIRE(first != kInvalidEntity);
    CHECK(registry.valid(first));
    CHECK(entity_index(first) == 0u);
    CHECK(entity_version(first) == kEntityFirstVersion);

    const u32 recycled_index = entity_index(first);
    const u32 old_version = entity_version(first);
    CHECK(registry.destroy(first));
    CHECK(!registry.valid(first));
    CHECK(!registry.destroy(first));

    const Entity second = registry.create();
    CHECK(entity_index(second) == recycled_index);
    CHECK(entity_version(second) == next_entity_version(old_version));
    CHECK(second != first);
    CHECK(registry.valid(second));

    CHECK(!registry.valid(kInvalidEntity));
    CHECK(!registry.valid(pack_entity(kEntityMaxIndex, kEntityFirstVersion)));
    CHECK(!registry.valid(pack_entity(0u, 0u)));

    // LIFO free list.
    const Entity a = registry.create();
    const Entity b = registry.create();
    registry.destroy(a);
    registry.destroy(b);
    const Entity c = registry.create();
    CHECK(entity_index(c) == entity_index(b));
    const Entity d = registry.create();
    CHECK(entity_index(d) == entity_index(a));
}

TEST_CASE(scene_sparse_set_swap_and_pop) {
    Registry registry;
    const Entity a = registry.create();
    const Entity b = registry.create();
    const Entity c = registry.create();

    registry.emplace<LabelComponent>(a).value = 1;
    registry.emplace<LabelComponent>(b).value = 2;
    registry.emplace<LabelComponent>(c).value = 3;

    CHECK(registry.remove<LabelComponent>(b));
    CHECK(!registry.has<LabelComponent>(b));
    CHECK(registry.has<LabelComponent>(a));
    CHECK(registry.has<LabelComponent>(c));
    CHECK(registry.get<LabelComponent>(a).value == 1);
    CHECK(registry.get<LabelComponent>(c).value == 3);
    CHECK(registry.pool<LabelComponent>()->size() == 2u);

    // patch is structural-version neutral.
    const u64 version_before_patch = registry.structural_version();
    CHECK(registry.patch<LabelComponent>(c, [](LabelComponent& label) { label.value = 42; }));
    CHECK(registry.get<LabelComponent>(c).value == 42);
    CHECK(registry.structural_version() == version_before_patch);

    // The moved last entity must still be found and its payload intact.
    CHECK(!registry.remove<LabelComponent>(b));
    CHECK(registry.remove<LabelComponent>(a));
    CHECK(registry.get<LabelComponent>(c).value == 42);

    // Tags carry no payload.
    registry.emplace<MarkerTag>(c);
    CHECK(registry.has<MarkerTag>(c));
    CHECK(registry.remove<MarkerTag>(c));
    CHECK(!registry.has<MarkerTag>(c));

    // Clear destroys every entity while bumping generations, so handles from
    // before the clear stay stale even though indexes are reused.
    CHECK(registry.remove<LabelComponent>(c));
    registry.clear();
    CHECK(!registry.valid(a));
    CHECK(!registry.valid(b));
    CHECK(!registry.valid(c));

    // Pseudo-random add/remove against a reference map.
    std::unordered_map<Entity, int> reference;
    u32 seed = 123456789u;
    for (int step = 0; step < 1000; ++step) {
        seed = seed * 1664525u + 1013904223u;
        if ((seed & 3u) == 0u) {
            const Entity entity = registry.create();
            const int value = static_cast<int>(seed >> 8);
            registry.emplace<LabelComponent>(entity).value = value;
            reference.emplace(entity, value);
        } else if (!reference.empty()) {
            seed = seed * 1664525u + 1013904223u;
            auto it = reference.begin();
            std::advance(it, static_cast<long>(seed % reference.size()));
            const Entity entity = it->first;
            CHECK(registry.remove<LabelComponent>(entity));
            reference.erase(it);
            CHECK(!registry.has<LabelComponent>(entity));
        }
        if (registry.pool<LabelComponent>() != nullptr) {
            CHECK(registry.pool<LabelComponent>()->size() == reference.size());
        }
    }
    for (const auto& [entity, value] : reference) {
        CHECK(registry.has<LabelComponent>(entity));
        CHECK(registry.get<LabelComponent>(entity).value == value);
    }
}

TEST_CASE(scene_view_include_exclude_and_missing_pools) {
    Registry registry;
    const Entity both = registry.create();
    const Entity only_a = registry.create();
    const Entity only_b = registry.create();
    const Entity a_excluded = registry.create();

    registry.emplace<PositionComponent>(both);
    registry.emplace<VelocityComponent>(both);
    registry.emplace<PositionComponent>(only_a);
    registry.emplace<VelocityComponent>(only_b);

    registry.emplace<PositionComponent>(a_excluded);
    registry.emplace<VelocityComponent>(a_excluded);
    registry.emplace<MarkerTag>(a_excluded);

    usize count = 0;
    for (Entity entity : registry.view<PositionComponent, VelocityComponent>()) {
        CHECK(registry.valid(entity));
        ++count;
    }
    CHECK(count == 2u);

    count = 0;
    for (Entity entity : registry.view<PositionComponent, VelocityComponent>(exclude<MarkerTag>())) {
        CHECK(entity != a_excluded);
        ++count;
    }
    CHECK(count == 1u);

    // Missing include -> empty view.
    struct NeverEmplaced {};
    count = 0;
    for (Entity entity : registry.view<PositionComponent, NeverEmplaced>()) {
        (void)entity;
        ++count;
    }
    CHECK(count == 0u);

    // Missing exclude is a no-op, never an invalid view.
    count = 0;
    for (Entity entity : registry.view<PositionComponent>(exclude<NeverEmplaced>())) {
        (void)entity;
        ++count;
    }
    CHECK(count == 3u);

    View<TypeList<PositionComponent>, TypeList<MarkerTag>> excluded_view(registry);
    CHECK(excluded_view.size_hint() == 3u);
}

TEST_CASE(scene_hierarchy_world_cycle_and_orphans) {
    Scene scene;
    const Entity root = scene.create_with_transform();
    const Entity child = scene.create_with_transform();
    const Entity grandchild = scene.create_with_transform();
    const Entity sibling = scene.create_with_transform();

    set_translation(scene, root, 10.0f, 0.0f, 0.0f);
    set_translation(scene, child, 0.0f, 5.0f, 0.0f);
    set_translation(scene, grandchild, 0.0f, 0.0f, 2.0f);
    set_translation(scene, sibling, 1.0f, 0.0f, 0.0f);

    CHECK(scene.set_parent(child, root));
    CHECK(scene.set_parent(grandchild, child));
    CHECK(scene.set_parent(sibling, root));

    // Cyclic and self links are rejected.
    CHECK(!scene.set_parent(root, grandchild));
    CHECK(!scene.set_parent(root, root));

    scene.transforms().resolve_all();
    const Mat4 root_world = scene.transforms().world_matrix(root);
    const Mat4 child_world = scene.transforms().world_matrix(child);
    const Mat4 grandchild_world = scene.transforms().world_matrix(grandchild);
    CHECK(near(grandchild_world.m[12], 10.0f));
    CHECK(near(grandchild_world.m[13], 5.0f));
    CHECK(near(grandchild_world.m[14], 2.0f));
    CHECK(near(child_world.m[12], 10.0f));
    CHECK(near(root_world.m[12], 10.0f));

    // Parent-before-child preorder with siblings in insertion order.
    const Array<Entity>& order = scene.hierarchy().order();
    REQUIRE(order.size() == 4u);
    CHECK(order[0] == root);
    CHECK(order[1] == child);
    CHECK(order[2] == grandchild);
    CHECK(order[3] == sibling);

    // A root move reaches every descendant.
    set_translation(scene, root, 20.0f, 0.0f, 0.0f);
    scene.transforms().resolve_dirty();
    CHECK(near(scene.transforms().world_matrix(grandchild).m[12], 20.0f));
    CHECK(near(scene.transforms().world_matrix(sibling).m[12], 21.0f));

    // A leaf move leaves its parent untouched.
    set_translation(scene, grandchild, 0.0f, 0.0f, 9.0f);
    scene.transforms().resolve_dirty();
    CHECK(near(scene.transforms().world_matrix(grandchild).m[14], 9.0f));
    CHECK(near(scene.transforms().world_matrix(child).m[14], 0.0f));

    // Destroying a parent orphans its children instead of deleting them.
    CHECK(scene.destroy(child));
    CHECK(scene.registry().valid(grandchild));
    CHECK(scene.hierarchy().parent(grandchild) == kInvalidEntity);
    scene.transforms().resolve_dirty();
    CHECK(near(scene.transforms().world_matrix(grandchild).m[12], 0.0f));
    CHECK(near(scene.transforms().world_matrix(grandchild).m[14], 9.0f));

    // Reparenting moves a subtree with preserve-world.
    const Mat4 before = scene.transforms().world_matrix(grandchild);
    CHECK(scene.set_parent_preserve_world(grandchild, sibling));
    scene.transforms().resolve_dirty();
    const Mat4 after = scene.transforms().world_matrix(grandchild);
    CHECK(near(after.m[12], before.m[12]));
    CHECK(near(after.m[13], before.m[13]));
    CHECK(near(after.m[14], before.m[14]));
}

// A world-preserving re-parent is refused when the parent's world matrix is not
// invertible, instead of silently writing a zero local transform.
//

// ("GeometryCore TMatrix3: add Inverse(bool&, RealType) to surface success/failure

// The report it added is what
// Scene::set_parent_preserve_world consumes here.
TEST_CASE(scene_reparent_preserve_world_refuses_a_degenerate_parent) {
    Scene scene;
    const Entity parent = scene.create_with_transform();
    const Entity child = scene.create_with_transform();

    set_translation(scene, parent, 4.0f, 0.0f, 0.0f);
    set_translation(scene, child, 1.0f, 0.0f, 0.0f);
    REQUIRE(scene.set_parent(child, parent));
    scene.transforms().resolve_all();

    // A degenerate parent: a zero scale on X makes its world matrix singular. The
    // child is a sibling at this point, so the re-parent is the one being tested.
    const Entity flat = scene.create_with_transform();
    Transform flat_local = scene.registry().get<TransformComponent>(flat).local;
    flat_local.scale = Vec3{0.0f, 1.0f, 1.0f};
    scene.transforms().set_local(flat, flat_local);
    scene.transforms().resolve_all();

    const Entity orphan = scene.create_with_transform();
    set_translation(scene, orphan, 2.0f, 0.0f, 0.0f);
    scene.transforms().resolve_all();
    const Mat4 orphan_world_before = scene.transforms().world_matrix(orphan);

    // Refused, and the hierarchy is untouched: the child stays where it was, so a
    // refusal cannot leave a half-applied re-parent behind.
    CHECK(!scene.set_parent_preserve_world(orphan, flat));
    scene.transforms().resolve_all();
    CHECK(scene.hierarchy().parent(orphan) == kInvalidEntity);
    const Mat4 orphan_world_after = scene.transforms().world_matrix(orphan);
    CHECK(near(orphan_world_after.m[12], orphan_world_before.m[12]));
    CHECK(near(orphan_world_after.m[13], orphan_world_before.m[13]));
    CHECK(near(orphan_world_after.m[14], orphan_world_before.m[14]));

    // Zero scale on Y (and Z) is the same refusal, so the rule is the matrix's
    // invertibility and not the axis that happened to be zero.
    const Entity flat_y = scene.create_with_transform();
    Transform flat_y_local = scene.registry().get<TransformComponent>(flat_y).local;
    flat_y_local.scale = Vec3{1.0f, 0.0f, 1.0f};
    scene.transforms().set_local(flat_y, flat_y_local);
    scene.transforms().resolve_all();
    CHECK(!scene.set_parent_preserve_world(orphan, flat_y));

    // A nearly-degenerate but invertible parent is still accepted, and the child's
    // world transform is preserved - the refusal is not a blanket "small is bad".
    const Entity tiny = scene.create_with_transform();
    Transform tiny_local = scene.registry().get<TransformComponent>(tiny).local;
    tiny_local.scale = Vec3{1.0e-3f, 1.0f, 1.0f};
    scene.transforms().set_local(tiny, tiny_local);
    scene.transforms().resolve_all();
    const Mat4 orphan_world = scene.transforms().world_matrix(orphan);
    CHECK(scene.set_parent_preserve_world(orphan, tiny));
    scene.transforms().resolve_all();
    CHECK(scene.hierarchy().parent(orphan) == tiny);
    const Mat4 re_parented = scene.transforms().world_matrix(orphan);
    CHECK(near(re_parented.m[12], orphan_world.m[12]));
    CHECK(near(re_parented.m[13], orphan_world.m[13]));
    CHECK(near(re_parented.m[14], orphan_world.m[14]));

    // The normal path is unchanged: an invertible parent preserves the world
    // transform exactly, which is what the suite above already pins.
    const Entity mover = scene.create_with_transform();
    set_translation(scene, mover, 5.0f, 0.0f, 0.0f);
    scene.transforms().resolve_all();
    const Mat4 mover_world = scene.transforms().world_matrix(mover);
    CHECK(scene.set_parent_preserve_world(mover, parent));
    scene.transforms().resolve_all();
    CHECK(scene.hierarchy().parent(mover) == parent);
    const Mat4 moved = scene.transforms().world_matrix(mover);
    CHECK(near(moved.m[12], mover_world.m[12]));
    CHECK(near(moved.m[13], mover_world.m[13]));
    CHECK(near(moved.m[14], mover_world.m[14]));
}

TEST_CASE(scene_hierarchy_deep_chain_is_iterative) {
    Scene scene;
    constexpr int kDepth = 10000;
    Entity parent = scene.create_with_transform();
    set_translation(scene, parent, 1.0f, 0.0f, 0.0f);
    const Entity root = parent;
    for (int depth = 1; depth < kDepth; ++depth) {
        const Entity child = scene.create_with_transform();
        set_translation(scene, child, 1.0f, 0.0f, 0.0f);
        REQUIRE(scene.set_parent(child, parent));
        parent = child;
    }
    scene.transforms().resolve_all();
    CHECK(scene.hierarchy().order().size() == static_cast<usize>(kDepth));
    CHECK(near(scene.transforms().world_matrix(parent).m[12], static_cast<f32>(kDepth)));

    set_translation(scene, root, 2.0f, 0.0f, 0.0f);
    scene.transforms().resolve_dirty();
    CHECK(near(scene.transforms().world_matrix(parent).m[12], static_cast<f32>(kDepth) + 1.0f));
}

TEST_CASE(scene_ten_thousand_entity_smoke) {
    Scene scene;
    scene.registry().reserve_entities(12000);

    constexpr int kRoots = 100;
    constexpr int kChildren = 10;
    constexpr int kGrandchildren = 10;

    std::vector<Entity> roots;
    roots.reserve(kRoots);
    Entity last = kInvalidEntity;
    for (int root_index = 0; root_index < kRoots; ++root_index) {
        const Entity root = scene.create_with_transform();
        set_translation(scene, root, static_cast<f32>(root_index), 0.0f, 0.0f);
        roots.push_back(root);
        for (int child_index = 0; child_index < kChildren; ++child_index) {
            const Entity child = scene.create_with_transform();
            set_translation(scene, child, 0.0f, static_cast<f32>(child_index), 0.0f);
            REQUIRE(scene.set_parent(child, root));
            for (int grandchild_index = 0; grandchild_index < kGrandchildren; ++grandchild_index) {
                const Entity grandchild = scene.create_with_transform();
                set_translation(scene, grandchild, 0.0f, 0.0f, 1.0f);
                REQUIRE(scene.set_parent(grandchild, child));
                last = grandchild;
            }
        }
    }

    CHECK(scene.registry().live_count() ==
          static_cast<usize>(kRoots * kChildren * kGrandchildren + kRoots + kRoots * kChildren));
    scene.transforms().resolve_all();
    CHECK(near(scene.transforms().world_matrix(last).m[14], 1.0f));

    // 1% dirty: move every 100th root and resolve incrementally.
    for (int index = 0; index < kRoots; index += 10) {
        set_translation(scene, roots[static_cast<usize>(index)], static_cast<f32>(index) + 100.0f, 0.0f,
                        0.0f);
    }
    scene.transforms().resolve_dirty();
    CHECK(near(scene.transforms().world_matrix(last).m[12], 99.0f));

    // Destroy a whole subtree root without touching the rest.
    CHECK(scene.destroy(roots.front()));
    CHECK(scene.registry().live_count() ==
          static_cast<usize>(kRoots * kChildren * kGrandchildren + kRoots + kRoots * kChildren) - 1u);
}

TEST_CASE(scene_serialization_round_trip_with_entity_remap) {
    Scene original;
    original.components().register_component<LinkComponent>("LinkComponent", 1, save_link, load_link);

    const Entity root = original.create_with_transform();
    const Entity child = original.create_with_transform();
    const Entity grandchild = original.create_with_transform();
    const Entity other_root = original.create_with_transform();

    original.registry().emplace<NameComponent>(root).name = "root";
    original.registry().emplace<NameComponent>(child).name = "child";
    original.registry().emplace<NameComponent>(grandchild).name = "grandchild";
    original.registry().emplace<NameComponent>(other_root).name = "other_root";

    RenderableComponent renderable;
    renderable.mesh = 7;
    renderable.material = 9;
    renderable.bounds = AABB::from_min_max(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{1.0f, 1.0f, 1.0f});
    original.registry().emplace<RenderableComponent>(grandchild, renderable);
    original.registry().emplace<VisibleTag>(grandchild);
    original.registry().emplace<LinkComponent>(grandchild).target = root;

    set_translation(original, root, 3.0f, 0.0f, 0.0f);
    set_translation(original, child, 0.0f, 4.0f, 0.0f);
    set_translation(original, grandchild, 0.0f, 0.0f, 5.0f);
    CHECK(original.set_parent(child, root));
    CHECK(original.set_parent(grandchild, child));
    original.transforms().resolve_all();

    const std::vector<u8> bytes = save_scene(original, original.components());
    CHECK(!bytes.empty());

    Scene loaded;
    loaded.components().register_component<LinkComponent>("LinkComponent", 1, save_link, load_link);
    REQUIRE(load_scene(loaded, loaded.components(), bytes));
    CHECK(loaded.registry().live_count() == 4u);

    const Entity loaded_root = find_by_name(loaded, "root");
    const Entity loaded_child = find_by_name(loaded, "child");
    const Entity loaded_grandchild = find_by_name(loaded, "grandchild");
    const Entity loaded_other = find_by_name(loaded, "other_root");
    REQUIRE(loaded_root != kInvalidEntity);
    REQUIRE(loaded_child != kInvalidEntity);
    REQUIRE(loaded_grandchild != kInvalidEntity);
    REQUIRE(loaded_other != kInvalidEntity);

    CHECK(loaded.hierarchy().parent(loaded_child) == loaded_root);
    CHECK(loaded.hierarchy().parent(loaded_grandchild) == loaded_child);
    CHECK(loaded.hierarchy().parent(loaded_other) == kInvalidEntity);

    const TransformComponent& loaded_transform = loaded.registry().get<TransformComponent>(loaded_grandchild);
    CHECK(near(loaded_transform.world_matrix.m[12], 3.0f));
    CHECK(near(loaded_transform.world_matrix.m[13], 4.0f));
    CHECK(near(loaded_transform.world_matrix.m[14], 5.0f));

    const LinkComponent& link = loaded.registry().get<LinkComponent>(loaded_grandchild);
    CHECK(link.target == loaded_root);

    const RenderableComponent& loaded_renderable =
        loaded.registry().get<RenderableComponent>(loaded_grandchild);
    CHECK(loaded_renderable.mesh == 7u);
    CHECK(loaded_renderable.material == 9u);
    CHECK(loaded.registry().has<VisibleTag>(loaded_grandchild));

    // Repeated save is byte-identical.
    const std::vector<u8> second = save_scene(loaded, loaded.components());
    CHECK(second == bytes);

    // A corrupt/foreign header is rejected.
    std::vector<u8> bad = bytes;
    bad[0] = 'X';
    Scene rejected;
    CHECK(!load_scene(rejected, rejected.components(), bad));
}

TEST_CASE(scene_serialization_destroyed_entity_reference_loads_as_invalid) {
    Scene original;
    const Entity attached = original.create_with_transform();
    const Entity doomed = original.create_with_transform();
    original.registry().emplace<NameComponent>(attached, NameComponent{"attached"});

    JointComponent joint;
    joint.body_a = attached;
    joint.body_b = doomed;
    original.registry().emplace<JointComponent>(attached, joint);
    REQUIRE(original.destroy(doomed));

    // Serial 0 belongs to the surviving entity, so a missing reference must use
    // the explicit sentinel rather than retargeting to serial 0.
    const std::vector<u8> bytes = save_scene(original, original.components());
    Scene loaded;
    REQUIRE(load_scene(loaded, loaded.components(), bytes));
    const Entity loaded_attached = find_by_name(loaded, "attached");
    REQUIRE(loaded_attached != kInvalidEntity);
    const JointComponent& loaded_joint = loaded.registry().get<JointComponent>(loaded_attached);
    CHECK(loaded_joint.body_a == loaded_attached);
    CHECK(loaded_joint.body_b == kInvalidEntity);
}

TEST_CASE(scene_scheduler_batches_exclusive_cycles_and_commands) {
    Scene scene;
    std::vector<char> trace;

    SystemDesc a;
    a.name = "A";
    a.stage = SystemStage::FrameStart;
    a.access.write<AccessComponentA>();
    a.run = [&trace](SystemContext&) { trace.push_back('A'); };
    scene.scheduler().add_system(std::move(a));

    SystemDesc b;
    b.name = "B";
    b.stage = SystemStage::FrameStart;
    b.access.read<AccessComponentA>();
    b.run = [&trace](SystemContext&) { trace.push_back('B'); };
    scene.scheduler().add_system(std::move(b));

    SystemDesc c;
    c.name = "C";
    c.stage = SystemStage::FrameStart;
    c.access.write<AccessComponentB>();
    c.run = [&trace](SystemContext&) { trace.push_back('C'); };
    scene.scheduler().add_system(std::move(c));

    SystemDesc end;
    end.name = "End";
    end.stage = SystemStage::FrameEnd;
    end.access.read<AccessComponentB>();
    end.run = [&trace](SystemContext&) { trace.push_back('D'); };
    scene.scheduler().add_system(std::move(end));

    scene.scheduler().build();
    CHECK(scene.scheduler().batch_count(SystemStage::FrameStart) == 2u);
    CHECK(scene.scheduler().batch_systems(SystemStage::FrameStart, 0u).size() == 2u);
    CHECK(scene.scheduler().batch_systems(SystemStage::FrameStart, 1u).size() == 1u);

    scene.update();
    REQUIRE(trace.size() == 4u);
    CHECK(trace[0] == 'A');
    CHECK(trace[1] == 'C');
    CHECK(trace[2] == 'B');
    CHECK(trace[3] == 'D');

    // Deferred structural changes are applied when the batch flushes.
    const Entity doomed = scene.create();
    const Entity spawned = scene.create();
    SystemDesc killer;
    killer.name = "Killer";
    killer.stage = SystemStage::PostPhysics;
    killer.access.exclusive = true;
    bool spawned_once = false;
    killer.run = [doomed, spawned, &spawned_once](SystemContext& context) {
        if (spawned_once) {
            return;
        }
        spawned_once = true;
        context.commands.add<LabelComponent>(spawned, LabelComponent{77});
        context.commands.destroy(doomed);
    };
    scene.scheduler().add_system(std::move(killer));
    scene.update();
    CHECK(!scene.registry().valid(doomed));
    CHECK(scene.registry().has<LabelComponent>(spawned));
    CHECK(scene.registry().get<LabelComponent>(spawned).value == 77);

    // Explicit cycles must terminate; the earliest system is broken out.
    SystemDesc x;
    x.name = "X";
    x.stage = SystemStage::PrePhysics;
    x.access.exclusive = true;
    x.before.push_back("Y");
    x.run = [&trace](SystemContext&) { trace.push_back('X'); };
    scene.scheduler().add_system(std::move(x));

    SystemDesc y;
    y.name = "Y";
    y.stage = SystemStage::PrePhysics;
    y.access.exclusive = true;
    y.before.push_back("X");
    y.run = [&trace](SystemContext&) { trace.push_back('Y'); };
    scene.scheduler().add_system(std::move(y));

    scene.scheduler().build();
    trace.clear();
    scene.update();
    CHECK(trace.size() == 6u);
}
