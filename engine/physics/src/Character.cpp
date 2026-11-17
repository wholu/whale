#include "PhysicsWorldImpl.h"

#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>

#include <algorithm>
#include <cmath>

namespace whale::physics {

namespace {

[[nodiscard]] JPH::ShapeRefC make_character_shape(const CharacterDesc& desc) {
    const JPH::CapsuleShapeSettings capsule_settings(desc.half_height, desc.radius);
    JPH::ShapeSettings::ShapeResult capsule_result = capsule_settings.Create();
    if (capsule_result.HasError()) {
        WHALE_LOG_ERROR("physics.character", "capsule creation failed: {}", capsule_result.GetError().c_str());
        return nullptr;
    }

    // Jolt expects the bottom of the character shape at the local origin.
    const JPH::RotatedTranslatedShapeSettings offset_settings(
        JPH::Vec3(0.0f, desc.half_height + desc.radius, 0.0f), JPH::Quat::sIdentity(),
        capsule_result.Get().GetPtr());
    JPH::ShapeSettings::ShapeResult offset_result = offset_settings.Create();
    if (offset_result.HasError()) {
        WHALE_LOG_ERROR("physics.character", "capsule offset failed: {}", offset_result.GetError().c_str());
        return nullptr;
    }
    return offset_result.Get();
}

[[nodiscard]] GroundState to_ground_state(JPH::CharacterBase::EGroundState state) {
    switch (state) {
    case JPH::CharacterBase::EGroundState::OnGround:
        return GroundState::OnGround;
    case JPH::CharacterBase::EGroundState::OnSteepGround:
        return GroundState::OnSteepGround;
    case JPH::CharacterBase::EGroundState::NotSupported:
        return GroundState::NotSupported;
    case JPH::CharacterBase::EGroundState::InAir:
        return GroundState::InAir;
    }
    return GroundState::InAir;
}

} // namespace

CharacterHandle PhysicsWorld::create_character(const CharacterDesc& desc, const Vec3& feet_position,
                                               const Quat& rotation) {
    Impl& impl = *impl_;

    JPH::ShapeRefC shape = make_character_shape(desc);
    if (shape == nullptr) {
        return kInvalidCharacter;
    }

    JPH::CharacterVirtualSettings settings;
    settings.mShape = shape;
    settings.mUp = JPH::Vec3(0.0f, 1.0f, 0.0f);
    settings.mMaxSlopeAngle = desc.max_slope_deg * (JPH::JPH_PI / 180.0f);
    settings.mMass = desc.mass;
    settings.mMaxStrength = desc.max_strength;
    settings.mPredictiveContactDistance = 0.1f;
    settings.mCharacterPadding = 0.02f;
    settings.mPenetrationRecoverySpeed = 1.0f;
    settings.mEnhancedInternalEdgeRemoval = true;
    if (desc.inner_body) {
        settings.mInnerBodyShape = shape;
        settings.mInnerBodyLayer = to_jolt_layer(desc.layer);
    }

    // CharacterVirtual is a Jolt RefTarget; Jolt's Ref owns the allocation.
    JPH::Ref<JPH::CharacterVirtual> character = new JPH::CharacterVirtual(
        &settings, detail::to_jolt_r(feet_position), detail::to_jolt(rotation), desc.user_data, &impl.system);
    if (character == nullptr) {
        return kInvalidCharacter;
    }

    u32 index = 0;
    if (!impl.free_character_slots.empty()) {
        index = impl.free_character_slots.back();
        impl.free_character_slots.pop_back();
    } else {
        index = static_cast<u32>(impl.character_slots.size());
        impl.character_slots.emplace_back();
    }

    CharacterSlot& slot = impl.character_slots[index];
    if (slot.generation == 0) {
        slot.generation = 1;
    }
    slot.alive = true;
    slot.desc = desc;
    slot.character = character;
    slot.desired_velocity = Vec3{};
    slot.want_jump = false;
    ++impl.character_count;

    return CharacterHandle{index, slot.generation};
}

void PhysicsWorld::destroy_character(CharacterHandle handle) {
    Impl& impl = *impl_;
    CharacterSlot* slot = impl.character_slot(handle);
    if (slot == nullptr) {
        return;
    }

    slot->alive = false;
    slot->generation = detail::next_generation(slot->generation);
    slot->character = nullptr;
    slot->desired_velocity = Vec3{};
    slot->want_jump = false;
    --impl.character_count;
    impl.free_character_slots.push_back(handle.index);
}

bool PhysicsWorld::character_alive(CharacterHandle handle) const noexcept {
    return impl_->character_slot(handle) != nullptr;
}

u32 PhysicsWorld::character_count() const noexcept { return impl_->character_count; }

u64 PhysicsWorld::character_substep_count() const noexcept { return impl_->character_substep_count; }

u32 PhysicsWorld::character_slot_count() const noexcept {
    return static_cast<u32>(impl_->character_slots.size());
}

CharacterHandle PhysicsWorld::character_handle_at(u32 slot_index) const noexcept {
    const Impl& impl = *impl_;
    if (slot_index >= impl.character_slots.size()) {
        return kInvalidCharacter;
    }
    const CharacterSlot& slot = impl.character_slots[slot_index];
    return slot.alive ? CharacterHandle{slot_index, slot.generation} : kInvalidCharacter;
}

u64 PhysicsWorld::character_user_data(CharacterHandle handle) const noexcept {
    const CharacterSlot* slot = impl_->character_slot(handle);
    return slot != nullptr ? slot->desc.user_data : 0;
}

void PhysicsWorld::update_character(CharacterHandle handle, f32 fixed_dt, const Vec3& desired_velocity,
                                    bool want_jump) {
    CharacterSlot* slot = impl_->character_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desired_velocity = desired_velocity;
    slot->want_jump = want_jump;
    simulate_character(*impl_, *slot, fixed_dt);
}

void PhysicsWorld::update_characters(f32 fixed_dt) {
    Impl& impl = *impl_;
    for (CharacterSlot& slot : impl.character_slots) {
        if (slot.alive) {
            simulate_character(impl, slot, fixed_dt);
        }
    }
}

void PhysicsWorld::set_character_position(CharacterHandle handle, const Vec3& feet_position,
                                          const Quat& rotation) {
    Impl& impl = *impl_;
    CharacterSlot* slot = impl.character_slot(handle);
    if (slot == nullptr || slot->character == nullptr) {
        return;
    }
    slot->character->SetPosition(detail::to_jolt_r(feet_position));
    slot->character->SetRotation(detail::to_jolt(rotation));
    slot->character->RefreshContacts(impl.system.GetDefaultBroadPhaseLayerFilter(to_jolt_layer(slot->desc.layer)),
                                     impl.system.GetDefaultLayerFilter(to_jolt_layer(slot->desc.layer)), {},
                                     {}, impl.temp_allocator);
}

void PhysicsWorld::set_character_input(CharacterHandle handle, const Vec3& desired_velocity, bool want_jump) {
    CharacterSlot* slot = impl_->character_slot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->desired_velocity = desired_velocity;
    slot->want_jump = want_jump;
}

void PhysicsWorld::set_character_velocity(CharacterHandle handle, const Vec3& velocity) {    CharacterSlot* slot = impl_->character_slot(handle);
    if (slot == nullptr || slot->character == nullptr) {
        return;
    }
    slot->desired_velocity = velocity;
    slot->character->SetLinearVelocity(detail::to_jolt(velocity));
}

CharacterState PhysicsWorld::get_character_state(CharacterHandle handle) const {
    const Impl& impl = *impl_;
    const CharacterSlot* slot = impl.character_slot(handle);
    if (slot == nullptr || slot->character == nullptr) {
        return {};
    }

    const JPH::CharacterVirtual& character = *slot->character;
    CharacterState state;
    state.position = detail::from_jolt(character.GetPosition());
    state.rotation = detail::from_jolt(character.GetRotation());
    state.linear_velocity = detail::from_jolt(character.GetLinearVelocity());
    state.ground_normal = detail::from_jolt(character.GetGroundNormal());
    state.ground_velocity = detail::from_jolt(character.GetGroundVelocity());
    state.ground = to_ground_state(character.GetGroundState());
    state.supported = character.IsSupported();
    state.on_ground = state.ground == GroundState::OnGround;
    state.on_steep_ground = state.ground == GroundState::OnSteepGround;
    if (state.ground == GroundState::InAir && state.ground_normal.x == 0.0f &&
        state.ground_normal.y == 0.0f && state.ground_normal.z == 0.0f) {
        state.ground_normal = Vec3{0.0f, 1.0f, 0.0f};
    }
    return state;
}

void simulate_character(PhysicsWorld::Impl& impl, CharacterSlot& slot, f32 fixed_dt) {
    if (slot.character == nullptr) {
        return;
    }

    JPH::CharacterVirtual& character = *slot.character;
    character.UpdateGroundVelocity();

    const JPH::Vec3 up = character.GetUp();
    const JPH::Vec3 velocity = character.GetLinearVelocity();
    const JPH::Vec3 vertical = up * velocity.Dot(up);
    const JPH::Vec3 ground_velocity = character.GetGroundVelocity();
    const bool moving_towards_ground = (velocity.Dot(up) - ground_velocity.Dot(up)) < 0.1f;

    JPH::Vec3 new_velocity;
    if (character.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround && moving_towards_ground) {
        new_velocity = ground_velocity;
        if (slot.want_jump && !character.IsSlopeTooSteep(character.GetGroundNormal())) {
            // Set, do not add: a buffered jump must not accumulate speed.
            new_velocity = ground_velocity - up * ground_velocity.Dot(up) + up * slot.desc.jump_speed;
        }
    } else {
        new_velocity = vertical;
    }

    new_velocity += detail::to_jolt(impl.config.gravity) * (slot.desc.gravity_scale * fixed_dt);

    const JPH::Vec3 desired = detail::to_jolt(slot.desired_velocity);
    new_velocity += desired - up * desired.Dot(up);

    new_velocity = character.CancelVelocityTowardsSteepSlopes(new_velocity);
    character.SetLinearVelocity(new_velocity);

    JPH::CharacterVirtual::ExtendedUpdateSettings settings;
    settings.mStickToFloorStepDown = -up * 0.5f;
    settings.mWalkStairsStepUp = up * slot.desc.step_height;
    settings.mWalkStairsMinStepForward = 0.02f;
    settings.mWalkStairsStepForwardTest = 0.15f;
    settings.mWalkStairsStepDownExtra = JPH::Vec3::sZero();

    const auto broad_phase_filter =
        impl.system.GetDefaultBroadPhaseLayerFilter(to_jolt_layer(slot.desc.layer));
    const auto object_layer_filter = impl.system.GetDefaultLayerFilter(to_jolt_layer(slot.desc.layer));

    // Split the move so every sweep covers a short span. The velocity is
    // constant across the fixed step (gravity was applied above), so sub-steps
    // sum to the same displacement the single call would have produced while
    // giving the contact solve a chance to see thin geometry at each segment.
    const f32 travel = character.GetLinearVelocity().Length() * fixed_dt;
    u32 substeps = 1;
    if (slot.desc.max_substep_distance > 0.0f && travel > slot.desc.max_substep_distance) {
        // Clamp the quotient in f32 first: a non-finite or explosive velocity
        // makes the direct f32->u32 conversion undefined before std::clamp
        // could ever see the result.
        const f32 steps_f = std::clamp(travel / slot.desc.max_substep_distance, 0.0f,
                                       static_cast<f32>(std::max(1u, slot.desc.max_substeps)));
        substeps = 1u + static_cast<u32>(steps_f);
        substeps = std::clamp(substeps, 1u, std::max(1u, slot.desc.max_substeps));
    }
    const f32 substep_dt = fixed_dt / static_cast<f32>(substeps);
    for (u32 substep = 0; substep < substeps; ++substep) {
        if (substep > 0) {
            // The ground body may have moved between segments (a pushed crate,
            // a lift); refresh the carried velocity before the next move.
            character.UpdateGroundVelocity();
        }
        character.ExtendedUpdate(substep_dt, detail::to_jolt(impl.config.gravity), settings,
                                 broad_phase_filter, object_layer_filter, {}, {}, impl.temp_allocator);
    }
    impl.character_substep_count += substeps;

    slot.want_jump = false;
    slot.desired_velocity = Vec3{};
}

} // namespace whale::physics
