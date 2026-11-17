#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/scene/Entity.h"

#include <utility>

namespace whale {

// Parent/child links stored separately from component pools.
//
// Nodes are indexed by entity index and guard against slot reuse with the
// full Entity in `self`. Sibling links make append/detach O(1). The preorder
// array (parents before children, siblings in insertion order) is rebuilt
// lazily and never reorders a component pool.
class Hierarchy {
public:
    static constexpr u32 kNoSlot = 0xFFFFFFFFu;

    struct Node {
        Entity self = kInvalidEntity;
        Entity parent = kInvalidEntity;
        Entity first_child = kInvalidEntity;
        Entity last_child = kInvalidEntity;
        Entity prev_sibling = kInvalidEntity;
        Entity next_sibling = kInvalidEntity;
        u32 child_count = 0;
    };

    void reset();

    // Exchanges hierarchy storage with another hierarchy.
    void swap_contents(Hierarchy& other) noexcept {
        using std::swap;
        swap(nodes_, other.nodes_);
        swap(order_, other.order_);
        swap(parent_slots_, other.parent_slots_);
        swap(subtree_sizes_, other.subtree_sizes_);
        swap(slot_of_index_, other.slot_of_index_);
        swap(order_dirty_, other.order_dirty_);
    }

    [[nodiscard]] bool exists(Entity entity) const noexcept { return find(entity) != nullptr; }
    [[nodiscard]] bool is_linked(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr && (node->parent != kInvalidEntity || node->first_child != kInvalidEntity);
    }

    [[nodiscard]] Entity parent(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr ? node->parent : kInvalidEntity;
    }
    [[nodiscard]] Entity first_child(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr ? node->first_child : kInvalidEntity;
    }
    [[nodiscard]] Entity last_child(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr ? node->last_child : kInvalidEntity;
    }
    [[nodiscard]] Entity next_sibling(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr ? node->next_sibling : kInvalidEntity;
    }
    [[nodiscard]] Entity prev_sibling(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr ? node->prev_sibling : kInvalidEntity;
    }
    [[nodiscard]] u32 child_count(Entity entity) const noexcept {
        const Node* node = find(entity);
        return node != nullptr ? node->child_count : 0u;
    }

    // Makes sure a node exists for a live entity without linking it.
    void touch_node(Entity entity);

    // Appends the child to the parent's child list. Rejects self-parenting
    // and cycles. Returns false when either endpoint is null.
    bool attach(Entity child, Entity parent);

    // Unlinks the entity from its parent; its own children stay attached.
    bool detach(Entity entity);

    // Detaches every direct child, making each one a root.
    usize orphan_children(Entity entity);

    // Detaches from the parent, orphans children, and drops the node.
    void forget(Entity entity);

    // Rebuilds the preorder, parent slots, and subtree sizes when dirty.
    // Iterative: a 10k-deep chain must not overflow the call stack.
    void ensure_order();

    [[nodiscard]] const Array<Entity>& order() {
        ensure_order();
        return order_;
    }
    [[nodiscard]] const Array<u32>& parent_slots() {
        ensure_order();
        return parent_slots_;
    }
    [[nodiscard]] const Array<u32>& subtree_sizes() {
        ensure_order();
        return subtree_sizes_;
    }

    // Preorder slot of a live entity, or kNoSlot.
    [[nodiscard]] u32 slot_of(Entity entity);

    // Bounded walk up from `entity`. Returns true when `ancestor` is reached.
    [[nodiscard]] bool is_descendant_of(Entity entity, Entity ancestor) const noexcept;

    [[nodiscard]] bool order_dirty() const noexcept { return order_dirty_; }
    void mark_order_dirty() noexcept { order_dirty_ = true; }

    [[nodiscard]] usize active_node_count() const noexcept;
    [[nodiscard]] const Array<Node>& nodes() const noexcept { return nodes_; }

private:
    [[nodiscard]] Node* find(Entity entity) noexcept {
        if (entity == kInvalidEntity) {
            return nullptr;
        }
        const usize index = entity_index(entity);
        if (index >= nodes_.size() || nodes_[index].self != entity) {
            return nullptr;
        }
        return &nodes_[index];
    }

    [[nodiscard]] const Node* find(Entity entity) const noexcept {
        if (entity == kInvalidEntity) {
            return nullptr;
        }
        const usize index = entity_index(entity);
        if (index >= nodes_.size() || nodes_[index].self != entity) {
            return nullptr;
        }
        return &nodes_[index];
    }

    Node& touch(Entity entity);
    void unlink_from_parent(Node& child) noexcept;
    bool cut_one_cycle_link();

    Array<Node> nodes_;
    Array<Entity> order_;
    Array<u32> parent_slots_;
    Array<u32> subtree_sizes_;
    Array<u32> slot_of_index_;
    bool order_dirty_ = true;
};

} // namespace whale
