#include "whale/editor/Selection.h"

#include "whale/scene/Registry.h"

#include <algorithm>
#include <utility>

namespace whale::editor {

void Selection::clear() {
    entities_.clear();
    active_ = kInvalidEntity;
}

void Selection::set(Entity entity) {
    entities_.clear();
    active_ = kInvalidEntity;
    if (entity != kInvalidEntity) {
        entities_.push_back(entity);
        active_ = entity;
    }
}

void Selection::add(Entity entity) {
    if (entity == kInvalidEntity || contains(entity)) {
        return;
    }
    entities_.push_back(entity);
    active_ = entity;
}

void Selection::remove(Entity entity) {
    const auto it = std::find(entities_.begin(), entities_.end(), entity);
    if (it == entities_.end()) {
        return;
    }
    entities_.erase(it);
    if (active_ == entity) {
        active_ = kInvalidEntity;
        ensure_active();
    }
}

void Selection::toggle(Entity entity) {
    if (contains(entity)) {
        remove(entity);
    } else {
        add(entity);
    }
}

void Selection::replace(Entity from, Entity to) {
    // No-op for an invalid mapping, a self-map, or when the old handle is not
    // selected. Never introduces a destroyed/invalid handle and never duplicates
    // an entry that is already selected.
    if (from == kInvalidEntity || to == kInvalidEntity || from == to || entities_.empty()) {
        return;
    }
    bool to_present = false;
    for (const Entity entity : entities_) {
        if (entity == to) {
            to_present = true;
            break;
        }
    }
    std::vector<Entity> remapped;
    remapped.reserve(entities_.size());
    bool found = false;
    for (const Entity entity : entities_) {
        if (entity != from) {
            remapped.push_back(entity);
            continue;
        }
        found = true;
        if (to_present) {
            // Keep the existing `to` at its original position and drop this
            // stale duplicate; order and active() stay intact.
            continue;
        }
        remapped.push_back(to);
        to_present = true;
    }
    if (!found) {
        return;
    }
    entities_ = std::move(remapped);
    if (active_ == from) {
        active_ = to;
    }
    ensure_active();
    selection_remap_detail::note_remap();
}

void Selection::remove_destroyed(Entity entity) {
    if (entity == kInvalidEntity || !contains(entity)) {
        return;
    }
    remove(entity);
    selection_remap_detail::note_removal();
}

bool Selection::contains(Entity entity) const {
    return std::find(entities_.begin(), entities_.end(), entity) != entities_.end();
}

void Selection::prune(const Registry& registry) {
    const auto stale = [&registry](Entity entity) { return !registry.valid(entity); };
    entities_.erase(std::remove_if(entities_.begin(), entities_.end(), stale), entities_.end());
    if (active_ != kInvalidEntity && !registry.valid(active_)) {
        active_ = kInvalidEntity;
    }
    ensure_active();
}

void Selection::ensure_active() {
    if (active_ == kInvalidEntity && !entities_.empty()) {
        active_ = entities_.back();
    }
    if (active_ != kInvalidEntity && entities_.empty()) {
        active_ = kInvalidEntity;
    }
}

} // namespace whale::editor
