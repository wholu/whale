#include "whale/editor/PlaySession.h"

#include "whale/core/Log.h"
#include "whale/scene/BinaryStream.h"
#include "whale/scene/ComponentRegistry.h"
#include "whale/scene/Scene.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace whale::editor {

PlaySession::PlaySession(Scene& edit_scene, PlayState& state) : edit_(edit_scene), state_(state) {
    state_.session = this;
    state_.available = true;
    sync_state();
}

PlaySession::~PlaySession() {
    // Leaving the editor while playing must not leave a half-restored edit world.
    if (status_ != PlayStatus::Stopped) {
        stop();
    }
    if (state_.session == this) {
        state_.session = nullptr;
    }
}

void PlaySession::play() {
    if (status_ == PlayStatus::Playing) {
        return;
    }
    if (status_ == PlayStatus::Paused) {
        status_ = PlayStatus::Playing;
        sync_state();
        return;
    }

    capture_snapshot();
    clone_edit_world();
    play_time_ = 0.0;
    status_ = PlayStatus::Playing;
    sync_state();
    WHALE_LOG_INFO("editor", "PIE play: {} entities cloned", mapping_.size());
}

void PlaySession::pause() {
    if (status_ != PlayStatus::Playing) {
        return;
    }
    status_ = PlayStatus::Paused;
    sync_state();
}

void PlaySession::resume() {
    if (status_ != PlayStatus::Paused) {
        return;
    }
    status_ = PlayStatus::Playing;
    sync_state();
}

void PlaySession::stop() {
    if (status_ == PlayStatus::Stopped) {
        return;
    }
    // Release play-world observers before the cloned scene is destroyed.
    if (before_stop) {
        before_stop();
    }
    restore_edit_world();
    discard_play_world();
    snapshot_.clear();
    play_time_ = 0.0;
    status_ = PlayStatus::Stopped;
    sync_state();
    WHALE_LOG_INFO("editor", "PIE stop: edit world restored");
}

void PlaySession::step(f32 fixed_delta) {
    if (status_ == PlayStatus::Stopped) {
        play();
    }
    if (!active()) {
        return;
    }
    // A step is an explicit single tick; leave the session paused afterwards.
    status_ = PlayStatus::Paused;
    advance(std::max(0.0f, fixed_delta) * time_scale_);
    sync_state();
}

void PlaySession::update(f32 delta_seconds) {
    if (status_ == PlayStatus::Playing) {
        advance(std::max(delta_seconds, 0.0f) * time_scale_);
    }
    sync_state();
}

void PlaySession::set_time_scale(f32 value) {
    time_scale_ = std::max(value, 0.0f);
    sync_state();
}

Entity PlaySession::play_entity(Entity edit_entity) const {
    for (const auto& [edit, play] : mapping_) {
        if (edit == edit_entity) {
            return play;
        }
    }
    return kInvalidEntity;
}

void PlaySession::sync_state() {
    state_.available = true;
    state_.playing = status_ == PlayStatus::Playing;
    state_.paused = status_ == PlayStatus::Paused;
    state_.play_time = play_time_;
    state_.time_scale = time_scale_;
    state_.session = this;
}

const ComponentInfo* PlaySession::component_info(ComponentTypeId type) const {
    for (const ComponentInfo* info : edit_.components().all_sorted_by_name()) {
        if (info->type_id == type) {
            return info;
        }
    }
    return nullptr;
}

void PlaySession::capture_snapshot() {
    snapshot_.clear();
    const Array<Entity> entities = edit_.registry().entities();
    snapshot_.reserve(entities.size());

    const Array<const ComponentInfo*> infos = edit_.components().all_sorted_by_name();
    for (Entity entity : entities) {
        EntitySnapshot record;
        record.entity = entity;
        record.parent = edit_.hierarchy().parent(entity);
        if (const TransformComponent* transform = edit_.registry().try_get<TransformComponent>(entity)) {
            record.transform = transform->local;
        }
        if (const EditorMaterialComponent* material =
                edit_.registry().try_get<EditorMaterialComponent>(entity)) {
            record.has_material = true;
            record.material = *material;
        }

        for (const ComponentInfo* info : infos) {
            const SparseSet* pool = edit_.registry().pool_by_id(info->type_id);
            if (pool == nullptr || !pool->contains(entity) || info->save == nullptr) {
                continue;
            }
            ComponentRecord component;
            component.type = info->type_id;
            BinaryWriter writer;
            ComponentWriteContext context;
            context.to_serial = [&entities](Entity value) -> u32 {
                for (usize index = 0; index < entities.size(); ++index) {
                    if (entities[index] == value) {
                        return static_cast<u32>(index);
                    }
                }
                return 0u;
            };
            info->save(pool->raw_of(entity), writer, context);
            component.payload = writer.data();
            record.components.push_back(std::move(component));
        }
        snapshot_.push_back(std::move(record));
    }
}

void PlaySession::clone_edit_world() {
    discard_play_world();
    play_ = std::make_unique<Scene>();
    mapping_.reserve(snapshot_.size());
    std::unordered_map<Entity, u32> serial;
    serial.reserve(snapshot_.size() * 2 + 1);
    for (usize index = 0; index < snapshot_.size(); ++index) {
        serial.emplace(snapshot_[index].entity, static_cast<u32>(index));
        const Entity play_entity = play_->registry().create();
        mapping_.emplace_back(snapshot_[index].entity, play_entity);
    }

    ComponentReadContext read_context;
    read_context.from_serial = [this](u32 value) -> Entity {
        return value < mapping_.size() ? mapping_[value].second : kInvalidEntity;
    };

    for (usize index = 0; index < snapshot_.size(); ++index) {
        const Entity play_entity = mapping_[index].second;
        const EntitySnapshot& source = snapshot_[index];
        for (const ComponentRecord& component : source.components) {
            const ComponentInfo* info = component_info(component.type);
            if (info == nullptr || info->create_pool == nullptr) {
                continue;
            }
            info->create_pool(play_->registry());
            SparseSet* destination = play_->registry().pool_by_id(component.type);
            if (destination == nullptr) {
                continue;
            }
            void* value = destination->emplace_default(play_entity);
            if (info->load != nullptr && !component.payload.empty()) {
                BinaryReader reader(component.payload);
                info->load(reader, static_cast<u32>(component.payload.size()), value, read_context);
            }
        }
        if (source.has_material) {
            play_->registry().emplace<EditorMaterialComponent>(play_entity, source.material);
        }
    }

    // Architecture links last: set_parent requires both transforms to exist.
    for (usize index = 0; index < snapshot_.size(); ++index) {
        const Entity parent = snapshot_[index].parent;
        if (parent == kInvalidEntity) {
            continue;
        }
        const auto found = serial.find(parent);
        if (found == serial.end()) {
            continue;
        }
        const Entity play_parent = mapping_[found->second].second;
        if (!play_->set_parent(mapping_[index].second, play_parent)) {
            WHALE_LOG_WARN("editor", "PIE clone dropped a hierarchy link for entity {}", snapshot_[index].entity);
        }
    }
    play_->transforms().resolve_all();
}

void PlaySession::preview_into_edit() {
    if (play_ == nullptr) {
        return;
    }
    for (const auto& [edit_entity, play_entity] : mapping_) {
        if (!edit_.registry().valid(edit_entity) || !play_->registry().valid(play_entity)) {
            continue;
        }
        const TransformComponent* source =
            play_->registry().try_get<TransformComponent>(play_entity);
        if (source != nullptr && edit_.registry().has<TransformComponent>(edit_entity)) {
            edit_.transforms().set_local(edit_entity, source->local);
        }
        const EditorMaterialComponent* source_material =
            play_->registry().try_get<EditorMaterialComponent>(play_entity);
        EditorMaterialComponent* destination_material =
            edit_.registry().try_get<EditorMaterialComponent>(edit_entity);
        if (source_material != nullptr && destination_material != nullptr) {
            *destination_material = *source_material;
        }
    }
}

void PlaySession::restore_edit_world() {
    ComponentReadContext read_context;
    read_context.from_serial = [this](u32 value) -> Entity {
        return value < snapshot_.size() ? snapshot_[value].entity : kInvalidEntity;
    };

    for (const EntitySnapshot& record : snapshot_) {
        if (!edit_.registry().valid(record.entity)) {
            continue;
        }
        for (const ComponentRecord& component : record.components) {
            const ComponentInfo* info = component_info(component.type);
            if (info == nullptr) {
                continue;
            }
            SparseSet* pool = edit_.registry().pool_by_id(component.type);
            if (pool == nullptr && info->create_pool != nullptr) {
                info->create_pool(edit_.registry());
                pool = edit_.registry().pool_by_id(component.type);
            }
            if (pool == nullptr) {
                continue;
            }
            if (!pool->contains(record.entity)) {
                (void)pool->emplace_default(record.entity);
            }
            void* value = const_cast<void*>(pool->raw_of(record.entity));
            if (info->load != nullptr && !component.payload.empty()) {
                BinaryReader reader(component.payload);
                info->load(reader, static_cast<u32>(component.payload.size()), value, read_context);
            }
            if (component.type == type_id<TransformComponent>()) {
                edit_.transforms().mark_transform_dirty(record.entity);
            }
        }

        if (record.has_material) {
            if (EditorMaterialComponent* material =
                    edit_.registry().try_get<EditorMaterialComponent>(record.entity)) {
                *material = record.material;
            } else {
                edit_.registry().emplace<EditorMaterialComponent>(record.entity, record.material);
            }
        } else {
            edit_.registry().remove<EditorMaterialComponent>(record.entity);
        }

        const Entity current_parent = edit_.hierarchy().parent(record.entity);
        if (current_parent != record.parent) {
            if (record.parent != kInvalidEntity) {
                (void)edit_.set_parent(record.entity, record.parent);
            } else {
                (void)edit_.detach(record.entity);
            }
        }
    }
    edit_.transforms().resolve_all();
}

void PlaySession::discard_play_world() {
    play_.reset();
    mapping_.clear();
}

void PlaySession::advance(f32 delta_seconds) {
    if (play_ == nullptr) {
        return;
    }
    play_time_ += static_cast<f64>(delta_seconds);
    if (tick) {
        tick(*play_, delta_seconds);
    }
    play_->update();
    play_->transforms().resolve_dirty();
    preview_into_edit();
}

} // namespace whale::editor
