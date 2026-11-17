// The prefab implementation. The helper namespaces and the members moved, verbatim and
// unchanged, into the units beside it:
//   PrefabAsset.cpp
//   PrefabScene.cpp
//   PrefabOverrides.cpp
//   PrefabSerialization.cpp
//   PrefabSupport.h (the helper namespaces)
//
// The include block stays here so the file still compiles and the target keeps one entry
// point.

#include "whale/editor/Prefab.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/Log.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/scene/BinaryStream.h"
#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "PrefabSupport.h"
namespace whale::editor {


namespace {
} // namespace

// ---------------------------------------------------------------------------
// Prefab asset
// ---------------------------------------------------------------------------


bool PrefabLibrary::has_cycle(const Prefab& prefab, std::string* error) const {
    return !prefab.validate_nesting(*this, error);
}

// ---------------------------------------------------------------------------
// Override / edit ordering
// ---------------------------------------------------------------------------

bool PrefabOverrideKey::operator<(const PrefabOverrideKey& other) const {
    if (instance != other.instance) {
        return instance < other.instance;
    }
    if (local_id != other.local_id) {
        return local_id < other.local_id;
    }
    if (component != other.component) {
        return component < other.component;
    }
    return field < other.field;
}

bool PrefabComponentEdit::operator<(const PrefabComponentEdit& other) const {
    if (instance != other.instance) {
        return instance < other.instance;
    }
    if (local_id != other.local_id) {
        return local_id < other.local_id;
    }
    return component < other.component;
}

bool PrefabNodeEdit::operator<(const PrefabNodeEdit& other) const {
    if (instance != other.instance) {
        return instance < other.instance;
    }
    return local_id < other.local_id;
}

// ---------------------------------------------------------------------------
// PrefabScene
// ---------------------------------------------------------------------------
namespace {
} // namespace

PrefabScene::PrefabScene(Scene& scene, PrefabLibrary* library) : scene_(scene), library_(library) {}

void PrefabScene::set_selection(Selection* selection) noexcept { selection_ = selection; }


const PrefabOverride* PrefabScene::find_override(const PrefabOverrideKey& key) const {
    return find_override_entry(overrides_, key);
}

void PrefabScene::sort_ledgers() {
    std::sort(overrides_.begin(), overrides_.end(),
              [](const PrefabOverride& a, const PrefabOverride& b) { return a.key < b.key; });
    std::sort(added_components_.begin(), added_components_.end());
    std::sort(removed_components_.begin(), removed_components_.end());
    std::sort(removed_nodes_.begin(), removed_nodes_.end());
}


PrefabRefreshResult PrefabScene::refresh_all() {
    PrefabRefreshResult aggregate;
    std::vector<Entity> roots;
    for (const PrefabInstance& instance : instances_) {
        if (instance.parent_instance == kInvalidEntity) {
            roots.push_back(instance.root);
        }
    }
    for (const Entity root : roots) {
        PrefabRefreshResult result = refresh_instance(root);
        aggregate.created.insert(aggregate.created.end(), result.created.begin(),
                                 result.created.end());
        aggregate.removed.insert(aggregate.removed.end(), result.removed.begin(),
                                 result.removed.end());
        aggregate.conflicts.insert(aggregate.conflicts.end(), result.conflicts.begin(),
                                   result.conflicts.end());
        aggregate.errors.insert(aggregate.errors.end(), result.errors.begin(),
                                result.errors.end());
        aggregate.refreshed = aggregate.refreshed || result.refreshed;
    }
    return aggregate;
}

PrefabApplyPlan PrefabScene::plan_apply(Entity instance_root) const {
    PrefabApplyPlan plan;
    const PrefabInstance* source = find_instance(instance_root);
    if (source == nullptr) {
        return plan;
    }
    for (const PrefabInstance& instance : instances_) {
        if (instance.asset != source->asset) {
            continue;
        }
        plan.affected_instances.push_back(instance.root);
        for (const PrefabOverride& entry : overrides_) {
            if (entry.key.instance == instance.root) {
                ++plan.override_count;
            }
        }
    }
    return plan;
}


} // namespace whale::editor

