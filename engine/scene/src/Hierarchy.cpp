#include "whale/scene/Hierarchy.h"

#include "whale/core/Log.h"

namespace whale {

namespace {

struct PendingNode {
    Entity entity;
    u32 parent_slot;
};

} // namespace

void Hierarchy::reset() {
    nodes_.clear();
    order_.clear();
    parent_slots_.clear();
    subtree_sizes_.clear();
    slot_of_index_.clear();
    order_dirty_ = true;
}

void Hierarchy::touch_node(Entity entity) {
    if (entity != kInvalidEntity) {
        (void)touch(entity);
    }
}

Hierarchy::Node& Hierarchy::touch(Entity entity) {
    const usize index = entity_index(entity);
    if (index >= nodes_.size()) {
        nodes_.resize(index + 1u);
    }
    Node& node = nodes_[index];
    if (node.self != entity) {
        node = Node{};
        node.self = entity;
        order_dirty_ = true;
    }
    return node;
}

void Hierarchy::unlink_from_parent(Node& child) noexcept {
    Node* parent_node = find(child.parent);
    if (parent_node != nullptr) {
        if (child.prev_sibling != kInvalidEntity) {
            if (Node* previous = find(child.prev_sibling)) {
                previous->next_sibling = child.next_sibling;
            }
        } else {
            parent_node->first_child = child.next_sibling;
        }

        if (child.next_sibling != kInvalidEntity) {
            if (Node* next = find(child.next_sibling)) {
                next->prev_sibling = child.prev_sibling;
            }
        } else {
            parent_node->last_child = child.prev_sibling;
        }

        if (parent_node->child_count > 0u) {
            --parent_node->child_count;
        }
    }
    child.parent = kInvalidEntity;
    child.prev_sibling = kInvalidEntity;
    child.next_sibling = kInvalidEntity;
}

bool Hierarchy::attach(Entity child, Entity parent) {
    if (child == kInvalidEntity || parent == kInvalidEntity || child == parent) {
        return false;
    }

    // Touching both first: either touch may grow the node array.
    touch(child);
    touch(parent);
    if (is_descendant_of(parent, child)) {
        return false;
    }

    Node& child_node = *find(child);
    Node& parent_node = *find(parent);

    if (child_node.parent == parent) {
        return true;
    }
    if (child_node.parent != kInvalidEntity) {
        unlink_from_parent(child_node);
    }

    child_node.parent = parent;
    child_node.prev_sibling = parent_node.last_child;
    child_node.next_sibling = kInvalidEntity;

    if (parent_node.last_child != kInvalidEntity) {
        if (Node* last = find(parent_node.last_child)) {
            last->next_sibling = child;
        }
    } else {
        parent_node.first_child = child;
    }
    parent_node.last_child = child;
    ++parent_node.child_count;
    order_dirty_ = true;
    return true;
}

bool Hierarchy::detach(Entity entity) {
    Node* node = find(entity);
    if (node == nullptr || node->parent == kInvalidEntity) {
        return false;
    }
    unlink_from_parent(*node);
    order_dirty_ = true;
    return true;
}

usize Hierarchy::orphan_children(Entity entity) {
    usize detached = 0;
    Entity child = first_child(entity);
    while (child != kInvalidEntity) {
        const Entity next = next_sibling(child);
        if (detach(child)) {
            ++detached;
        }
        child = next;
    }
    return detached;
}

void Hierarchy::forget(Entity entity) {
    Node* node = find(entity);
    if (node == nullptr) {
        return;
    }
    if (node->parent != kInvalidEntity) {
        unlink_from_parent(*node);
    }
    orphan_children(entity);
    *node = Node{};
    order_dirty_ = true;
}

bool Hierarchy::is_descendant_of(Entity entity, Entity ancestor) const noexcept {
    if (entity == kInvalidEntity || ancestor == kInvalidEntity) {
        return false;
    }
    Entity current = entity;
    usize steps = 0;
    const usize limit = nodes_.size() + 1u;
    while (current != kInvalidEntity && steps++ < limit) {
        if (current == ancestor) {
            return true;
        }
        const Node* node = find(current);
        if (node == nullptr) {
            return false;
        }
        current = node->parent;
    }
    return false;
}

usize Hierarchy::active_node_count() const noexcept {
    usize count = 0;
    for (const Node& node : nodes_) {
        if (node.self != kInvalidEntity) {
            ++count;
        }
    }
    return count;
}

bool Hierarchy::cut_one_cycle_link() {
    const usize count = nodes_.size();
    for (usize index = 0; index < count; ++index) {
        if (nodes_[index].self == kInvalidEntity) {
            continue;
        }
        if (slot_of_index_.size() > index && slot_of_index_[index] != kNoSlot) {
            continue;
        }

        // Walk upward, looking for the first repeated node. It lies on the
        // cycle; cutting its parent link turns that component into a tree.
        Array<Entity> path;
        Entity cursor = nodes_[index].self;
        Entity cycle_node = kInvalidEntity;
        usize steps = 0;
        while (cursor != kInvalidEntity && steps++ <= count + 1u) {
            for (Entity visited : path) {
                if (visited == cursor) {
                    cycle_node = cursor;
                    break;
                }
            }
            if (cycle_node != kInvalidEntity) {
                break;
            }
            path.push_back(cursor);
            const Node* node = find(cursor);
            if (node == nullptr) {
                break;
            }
            cursor = node->parent;
        }

        // A dangling parent (missing node) also makes the component
        // unreachable; cut the starting entity instead.
        Entity to_cut = cycle_node != kInvalidEntity ? cycle_node : nodes_[index].self;
        Node* node = find(to_cut);
        if (node != nullptr && node->parent != kInvalidEntity) {
            WHALE_LOG_WARN("scene.hierarchy",
                         "cutting corrupt parent link {} -> {} so the hierarchy stays a tree", to_cut,
                         node->parent);
            unlink_from_parent(*node);
            return true;
        }
    }
    return false;
}

void Hierarchy::ensure_order() {
    if (!order_dirty_) {
        return;
    }

    const usize active = active_node_count();
    for (;;) {
        order_.clear();
        parent_slots_.clear();
        slot_of_index_.clear();
        slot_of_index_.resize(nodes_.size());
        for (u32& slot : slot_of_index_) {
            slot = kNoSlot;
        }

        Array<u8> visited;
        visited.resize(nodes_.size());
        Array<PendingNode> stack;

        for (usize index = 0; index < nodes_.size(); ++index) {
            const Node& root = nodes_[index];
            if (root.self == kInvalidEntity || root.parent != kInvalidEntity) {
                continue;
            }
            stack.push_back(PendingNode{root.self, kNoSlot});
            while (!stack.empty()) {
                const PendingNode pending = stack.back();
                stack.pop_back();

                const usize entity_idx = entity_index(pending.entity);
                if (entity_idx >= visited.size()) {
                    // A stale sibling/child Entity indexes past the node
                    // table. The links are treated as suspect here (the
                    // cycle-cut below repairs them), so refuse to write out of
                    // bounds instead of trusting the index.
                    continue;
                }
                if (visited[entity_idx] != 0u) {
                    continue;
                }
                visited[entity_idx] = 1u;

                const u32 slot = static_cast<u32>(order_.size());
                order_.push_back(pending.entity);
                parent_slots_.push_back(pending.parent_slot);
                slot_of_index_[entity_idx] = slot;

                Node* node = find(pending.entity);
                if (node == nullptr) {
                    continue;
                }
                // Push last-to-first so the first child is popped first.
                for (Entity child = node->last_child; child != kInvalidEntity; child = prev_sibling(child)) {
                    stack.push_back(PendingNode{child, slot});
                }
            }
        }

        if (order_.size() == active) {
            break;
        }
        if (!cut_one_cycle_link()) {
            // Nothing left to cut: drop unreachable nodes defensively.
            for (usize index = 0; index < nodes_.size(); ++index) {
                if (nodes_[index].self != kInvalidEntity && visited[index] == 0u) {
                    nodes_[index] = Node{};
                }
            }
            break;
        }
    }

    subtree_sizes_.clear();
    subtree_sizes_.resize(order_.size());
    for (u32& size : subtree_sizes_) {
        size = 1u;
    }
    for (usize slot = order_.size(); slot-- > 0;) {
        const u32 parent_slot = parent_slots_[slot];
        if (parent_slot != kNoSlot) {
            WHALE_ASSERT(parent_slot < slot, "preorder violated: parent must precede its child");
            subtree_sizes_[parent_slot] += subtree_sizes_[slot];
        }
    }

    order_dirty_ = false;
}

u32 Hierarchy::slot_of(Entity entity) {
    ensure_order();
    if (entity == kInvalidEntity) {
        return kNoSlot;
    }
    const usize index = entity_index(entity);
    if (index >= slot_of_index_.size()) {
        return kNoSlot;
    }
    const u32 slot = slot_of_index_[index];
    return slot != kNoSlot && slot < order_.size() && order_[slot] == entity ? slot : kNoSlot;
}

} // namespace whale
