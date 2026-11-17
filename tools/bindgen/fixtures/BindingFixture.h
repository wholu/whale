#pragma once

// M17.2 bindgen fixture. These are representative reflected engine types, not
// game components: they exercise every boundary kind the generator supports
// (trivially copyable fields, Entity/asset handles, Vec/Quat/Mat4, enums,
// arrays, and strings as opaque handles).
//
// The production dump will register the real scene/asset components. Keeping
// the fixture here lets the tool and its golden tests build with graphics off
// and without touching engine/scene in this lane.

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/reflection/Reflect.h"
#include "whale/reflection/Reflection.h"

#include <string>
#include <vector>

enum class DemoDamageType : whale::u8 {
    Physical = 1,
    Fire = 2,
    Ice = 7,
};

WHALE_ENUM(DemoDamageType, WHALE_ENUM_VALUE(DemoDamageType, Physical), WHALE_ENUM_VALUE(DemoDamageType, Fire),
         WHALE_ENUM_VALUE(DemoDamageType, Ice));

struct DemoTransform {
    whale::Vec3 position{};
    whale::Quat rotation = whale::Quat::identity();
    whale::Vec3 scale{1.0f, 1.0f, 1.0f};

    WHALE_REFLECT(DemoTransform,
                WHALE_TYPE_FLAGS(whale::reflection::TypeFlags::Component |
                               whale::reflection::TypeFlags::Serializable),
                WHALE_FIELD(DemoTransform, position), WHALE_FIELD(DemoTransform, rotation),
                WHALE_FIELD(DemoTransform, scale))
};

struct DemoCharacter {
    whale::Vec3 position{};
    whale::Quat rotation = whale::Quat::identity();
    whale::Vec3 scale{1.0f, 1.0f, 1.0f};
    bool alive = true;
    whale::i32 health = 100;
    whale::f32 speed = 5.0f;
    whale::u32 target = 0; // Entity handle (20-bit index + 12-bit generation)
    whale::u64 weapon = 0; // AssetHandle placeholder until M16 lands
    std::string name;
    DemoDamageType damage = DemoDamageType::Physical;
    whale::i32 samples[4] = {1, 2, 3, 4};

    WHALE_REFLECT(DemoCharacter,
                WHALE_TYPE_FLAGS(whale::reflection::TypeFlags::Component |
                               whale::reflection::TypeFlags::Serializable),
                WHALE_FIELD(DemoCharacter, position), WHALE_FIELD(DemoCharacter, rotation),
                WHALE_FIELD(DemoCharacter, scale), WHALE_FIELD(DemoCharacter, alive),
                WHALE_FIELD(DemoCharacter, health), WHALE_FIELD(DemoCharacter, speed),
                WHALE_FIELD_AS(DemoCharacter, target, whale::reflection::FieldKind::Entity),
                WHALE_FIELD_AS(DemoCharacter, weapon, whale::reflection::FieldKind::Asset),
                WHALE_FIELD(DemoCharacter, name), WHALE_FIELD_TYPE(DemoCharacter, damage, DemoDamageType),
                WHALE_FIELD(DemoCharacter, samples))
};

struct DemoMatrixHolder {
    whale::Mat4 local_matrix = whale::Mat4::identity();
    whale::Vec2 uv{};
    whale::Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    WHALE_REFLECT(DemoMatrixHolder, WHALE_FIELD(DemoMatrixHolder, local_matrix), WHALE_FIELD(DemoMatrixHolder, uv),
                WHALE_FIELD(DemoMatrixHolder, color))
};

WHALE_REGISTER_TYPE(DemoTransform);
WHALE_REGISTER_TYPE(DemoCharacter);
WHALE_REGISTER_TYPE(DemoMatrixHolder);

namespace whale::bindgen_fixture {

// The dump tool and tests bind exactly these types, so unrelated registry
// entries (for example test-reflection fixtures) never leak into goldens.
[[nodiscard]] inline std::vector<const reflection::TypeInfo*> types() {
    std::vector<const reflection::TypeInfo*> result;
    for (const char* name : {"DemoCharacter", "DemoDamageType", "DemoMatrixHolder", "DemoTransform"}) {
        if (const reflection::TypeInfo* type = reflection::registry().find_type(name)) {
            result.push_back(type);
        }
    }
    return result;
}

} // namespace whale::bindgen_fixture
