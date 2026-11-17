#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/reflection/FieldAccess.h"
#include "whale/reflection/Reflect.h"
#include "whale/reflection/Reflection.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace whale;
using namespace whale::reflection;

namespace {

struct CustomBlob {
    i32 tag = 0;
    f32 weight = 0.0f;
};

enum class TestColor : u8 {
    Red = 1,
    Green = 2,
    Blue = 7,
};

struct BaseThing {
    i32 base_value = 0;

    WHALE_REFLECT(BaseThing, WHALE_FIELD(BaseThing, base_value))
};

struct DerivedThing : BaseThing {
    f32 extra = 0.0f;

    WHALE_REFLECT(DerivedThing, WHALE_BASE(BaseThing), WHALE_FIELD(DerivedThing, extra))
};

// Class is a replacement for the builder's default Struct category.
struct ClassThing {
    i32 value = 0;

    WHALE_REFLECT(ClassThing, WHALE_TYPE_FLAGS(TypeFlags::Class | TypeFlags::Abstract),
                WHALE_FIELD(ClassThing, value))
};

// The explicit-offset escape hatch works without a default constructor.
struct NoDefaultThing {
    i32 value;
    explicit NoDefaultThing(i32 initial) : value(initial) {}

    WHALE_REFLECT(NoDefaultThing, WHALE_FIELD_OFFSET(NoDefaultThing, value, 0))
};

struct AllKinds {
    bool flag = false;
    i8 int8_value = 0;
    i16 int16_value = 0;
    i32 int32_value = 0;
    i64 int64_value = 0;
    u8 uint8_value = 0;
    u16 uint16_value = 0;
    u32 uint32_value = 0;
    u64 uint64_value = 0;
    f32 float_value = 0.0f;
    f64 double_value = 0.0;
    Vec2 vec2_value{};
    Vec3 vec3_value{};
    Vec4 vec4_value{};
    Quat quat_value = Quat::identity();
    Mat4 mat4_value = Mat4::identity();
    std::string text;
    u32 entity = 0;
    u64 asset = 0;
    CustomBlob custom{};
    TestColor color = TestColor::Red;
    i32 numbers[3] = {1, 2, 3};
    i32 health = 100;
    i32 editor_only = 0;

    WHALE_REFLECT(AllKinds, WHALE_TYPE_FLAGS(TypeFlags::Component | TypeFlags::Serializable),
                WHALE_FIELD(AllKinds, flag), WHALE_FIELD(AllKinds, int8_value), WHALE_FIELD(AllKinds, int16_value),
                WHALE_FIELD(AllKinds, int32_value), WHALE_FIELD(AllKinds, int64_value),
                WHALE_FIELD(AllKinds, uint8_value), WHALE_FIELD(AllKinds, uint16_value),
                WHALE_FIELD(AllKinds, uint32_value), WHALE_FIELD(AllKinds, uint64_value),
                WHALE_FIELD(AllKinds, float_value), WHALE_FIELD(AllKinds, double_value),
                WHALE_FIELD(AllKinds, vec2_value), WHALE_FIELD(AllKinds, vec3_value),
                WHALE_FIELD(AllKinds, vec4_value), WHALE_FIELD(AllKinds, quat_value),
                WHALE_FIELD(AllKinds, mat4_value), WHALE_FIELD(AllKinds, text),
                WHALE_FIELD_AS(AllKinds, entity, FieldKind::Entity),
                WHALE_FIELD_AS(AllKinds, asset, FieldKind::Asset), WHALE_FIELD_TYPE(AllKinds, custom, CustomBlob),
                WHALE_FIELD_TYPE(AllKinds, color, TestColor), WHALE_FIELD(AllKinds, numbers),
                WHALE_FIELD(AllKinds, health, FieldFlags::Serialize | FieldFlags::Editor | FieldFlags::Range,
                          0.0, 100.0),
                WHALE_FIELD(AllKinds, editor_only, FieldFlags::Editor | FieldFlags::ReadOnly))
};

} // namespace

WHALE_ENUM(TestColor, WHALE_ENUM_VALUE(TestColor, Red), WHALE_ENUM_VALUE(TestColor, Green),
         WHALE_ENUM_VALUE(TestColor, Blue));

WHALE_REGISTER_TYPE(BaseThing);
WHALE_REGISTER_TYPE(DerivedThing);
WHALE_REGISTER_TYPE(ClassThing);
WHALE_REGISTER_TYPE(NoDefaultThing);
WHALE_REGISTER_TYPE(AllKinds);

namespace {

template<typename T, typename M> usize offset_of(M T::* member) {
    T object{};
    return static_cast<usize>(reinterpret_cast<const std::byte*>(std::addressof(object.*member)) -
                              reinterpret_cast<const std::byte*>(std::addressof(object)));
}

FieldInfo raw_field(std::string name, u32 offset, u32 size, u32 alignment) {
    FieldInfo field;
    field.name = std::move(name);
    field.offset = offset;
    field.size = size;
    field.alignment = alignment;
    field.kind = FieldKind::Int32;
    field.flags = FieldFlags::Serialize;
    return field;
}

struct VisitCounts {
    usize all = 0;
    usize serialized = 0;
    usize editor = 0;
    bool saw_health = false;
};

bool count_field(void* context, const TypeInfo&, const FieldInfo& field, void* data) {
    auto& counts = *static_cast<VisitCounts*>(context);
    ++counts.all;
    if (field.has_flag(FieldFlags::Serialize)) {
        ++counts.serialized;
    }
    if (field.has_flag(FieldFlags::Editor)) {
        ++counts.editor;
    }
    if (field.name == "health" && data != nullptr) {
        counts.saw_health = true;
    }
    return true;
}

bool count_const_field(void* context, const TypeInfo&, const FieldInfo& field, const void* data) {
    auto& counts = *static_cast<VisitCounts*>(context);
    ++counts.all;
    if (field.name == "health" && data != nullptr) {
        counts.saw_health = true;
    }
    return true;
}

} // namespace

TEST_CASE(reflection_registers_type_and_all_field_kinds) {
    const TypeInfo* type = registry().find_type("AllKinds");
    REQUIRE(type != nullptr);
    CHECK(type->id == hash_type_name("AllKinds"));
    CHECK(registry().find_type(type->id) == type);
    CHECK(type->size == sizeof(AllKinds));
    CHECK(type->alignment == alignof(AllKinds));
    CHECK(type->has_flag(TypeFlags::Component));
    CHECK(type->has_flag(TypeFlags::Serializable));
    CHECK(type->schema_hash == compute_schema_hash(*type));

#define CHECK_MEMBER(member, expected_kind, expected_size, expected_count)                                   \
    do {                                                                                                     \
        const FieldInfo* field = type->find_field(#member);                                                  \
        REQUIRE(field != nullptr);                                                                           \
        CHECK(field->offset == offset_of(&AllKinds::member));                                                \
        CHECK(field->size == (expected_size));                                                               \
        CHECK(field->alignment == alignof(decltype(AllKinds::member)));                                      \
        CHECK(field->element_count == (expected_count));                                                     \
        CHECK(field->kind == (expected_kind));                                                               \
    } while (false)

    CHECK_MEMBER(flag, FieldKind::Bool, sizeof(bool), 1);
    CHECK_MEMBER(int8_value, FieldKind::Int8, sizeof(i8), 1);
    CHECK_MEMBER(int16_value, FieldKind::Int16, sizeof(i16), 1);
    CHECK_MEMBER(int32_value, FieldKind::Int32, sizeof(i32), 1);
    CHECK_MEMBER(int64_value, FieldKind::Int64, sizeof(i64), 1);
    CHECK_MEMBER(uint8_value, FieldKind::UInt8, sizeof(u8), 1);
    CHECK_MEMBER(uint16_value, FieldKind::UInt16, sizeof(u16), 1);
    CHECK_MEMBER(uint32_value, FieldKind::UInt32, sizeof(u32), 1);
    CHECK_MEMBER(uint64_value, FieldKind::UInt64, sizeof(u64), 1);
    CHECK_MEMBER(float_value, FieldKind::Float, sizeof(f32), 1);
    CHECK_MEMBER(double_value, FieldKind::Double, sizeof(f64), 1);
    CHECK_MEMBER(vec2_value, FieldKind::Vec2, sizeof(Vec2), 1);
    CHECK_MEMBER(vec3_value, FieldKind::Vec3, sizeof(Vec3), 1);
    CHECK_MEMBER(vec4_value, FieldKind::Vec4, sizeof(Vec4), 1);
    CHECK_MEMBER(quat_value, FieldKind::Quat, sizeof(Quat), 1);
    CHECK_MEMBER(mat4_value, FieldKind::Mat4, sizeof(Mat4), 1);
    CHECK_MEMBER(text, FieldKind::String, sizeof(std::string), 1);
    CHECK_MEMBER(entity, FieldKind::Entity, sizeof(u32), 1);
    CHECK_MEMBER(asset, FieldKind::Asset, sizeof(u64), 1);
    CHECK_MEMBER(custom, FieldKind::Custom, sizeof(CustomBlob), 1);
    CHECK_MEMBER(color, FieldKind::Enum, sizeof(TestColor), 1);
    CHECK_MEMBER(numbers, FieldKind::Int32, sizeof(i32), 3);
    CHECK_MEMBER(health, FieldKind::Int32, sizeof(i32), 1);
    CHECK_MEMBER(editor_only, FieldKind::Int32, sizeof(i32), 1);

#undef CHECK_MEMBER

    const FieldInfo* health = type->find_field("health");
    REQUIRE(health != nullptr);
    CHECK(health->has_flag(FieldFlags::Serialize));
    CHECK(health->has_flag(FieldFlags::Editor));
    CHECK(health->has_flag(FieldFlags::Range));
    CHECK_NEAR(health->range_min, 0.0, 1.0e-9);
    CHECK_NEAR(health->range_max, 100.0, 1.0e-9);

    const FieldInfo* editor_only = type->find_field("editor_only");
    REQUIRE(editor_only != nullptr);
    CHECK(editor_only->has_flag(FieldFlags::Editor));
    CHECK(editor_only->has_flag(FieldFlags::ReadOnly));
    CHECK(!editor_only->has_flag(FieldFlags::Serialize));

    CHECK(type->find_field("custom")->type_name == "CustomBlob");
    CHECK(type->find_field("color")->type_name == "TestColor");

    const TypeInfo* derived = registry().find_type("DerivedThing");
    REQUIRE(derived != nullptr);
    CHECK(derived->base_name == "BaseThing");
    CHECK(derived->base_id == hash_type_name("BaseThing"));
    const FieldInfo* extra = derived->find_field("extra");
    REQUIRE(extra != nullptr);
    CHECK(extra->offset == offset_of(&DerivedThing::extra));
}

TEST_CASE(reflection_builder_replaces_category_and_accepts_explicit_offsets) {
    const TypeInfo* class_type = registry().find_type("ClassThing");
    REQUIRE(class_type != nullptr);
    CHECK(class_type->has_flag(TypeFlags::Class));
    CHECK(!class_type->has_flag(TypeFlags::Struct));
    CHECK(class_type->has_flag(TypeFlags::Abstract));

    const TypeInfo* no_default = registry().find_type("NoDefaultThing");
    REQUIRE(no_default != nullptr);
    const FieldInfo* value = no_default->find_field("value");
    REQUIRE(value != nullptr);
    CHECK(value->offset == 0);
    CHECK(value->size == sizeof(i32));
}

TEST_CASE(reflection_registers_enum_values) {
    const TypeInfo* type = registry().find_type("TestColor");
    REQUIRE(type != nullptr);
    CHECK(type->is_enum());
    CHECK(type->size == sizeof(TestColor));
    CHECK(type->alignment == alignof(TestColor));
    REQUIRE(type->enumerators.size() == 3);
    CHECK(type->find_enumerator("Red")->value == 1);
    CHECK(type->find_enumerator("Green")->value == 2);
    CHECK(type->find_enumerator("Blue")->value == 7);
    CHECK(registry().find_type(type->id) == type);
}

TEST_CASE(reflection_rejects_duplicates_and_invalid_metadata) {
    TypeInfo duplicate;
    duplicate.name = "AllKinds";
    duplicate.size = 8;
    duplicate.alignment = 4;
    duplicate.flags = TypeFlags::Struct;
    const RegistrationResult duplicate_result = registry().register_type(std::move(duplicate));
    CHECK(duplicate_result.error == RegistrationError::DuplicateType);
    CHECK(!duplicate_result.ok());
    CHECK(duplicate_result.type == nullptr);

    TypeId collision_id = 0x123456789ABCDEF1ull;
    while (registry().find_type(collision_id) != nullptr) {
        ++collision_id;
    }

    TypeInfo collision_a;
    collision_a.name = "__reflection_collision_a";
    collision_a.id = collision_id;
    collision_a.size = 4;
    collision_a.alignment = 4;
    collision_a.flags = TypeFlags::Struct;
    const RegistrationResult collision_a_result = registry().register_type(std::move(collision_a));
    REQUIRE(collision_a_result.ok());

    TypeInfo collision_b;
    collision_b.name = "__reflection_collision_b";
    collision_b.id = collision_id;
    collision_b.size = 4;
    collision_b.alignment = 4;
    collision_b.flags = TypeFlags::Struct;
    const RegistrationResult collision_b_result = registry().register_type(std::move(collision_b));
    CHECK(collision_b_result.error == RegistrationError::TypeIdCollision);

    TypeInfo bad_name;
    bad_name.size = 4;
    bad_name.alignment = 4;
    bad_name.flags = TypeFlags::Struct;
    CHECK(registry().register_type(std::move(bad_name)).error == RegistrationError::InvalidName);

    TypeInfo bad_fields;
    bad_fields.name = "__reflection_bad_fields";
    bad_fields.size = 8;
    bad_fields.alignment = 4;
    bad_fields.flags = TypeFlags::Struct;
    bad_fields.fields.push_back(raw_field("value", 0, 4, 4));
    bad_fields.fields.push_back(raw_field("value", 4, 4, 4));
    CHECK(registry().register_type(std::move(bad_fields)).error == RegistrationError::DuplicateField);

    TypeInfo outside;
    outside.name = "__reflection_outside";
    outside.size = 8;
    outside.alignment = 4;
    outside.flags = TypeFlags::Struct;
    outside.fields.push_back(raw_field("value", 8, 4, 4));
    CHECK(registry().register_type(std::move(outside)).error == RegistrationError::InvalidField);

    TypeInfo bad_range;
    bad_range.name = "__reflection_bad_range";
    bad_range.size = 4;
    bad_range.alignment = 4;
    bad_range.flags = TypeFlags::Struct;
    FieldInfo ranged = raw_field("value", 0, 4, 4);
    ranged.kind = FieldKind::Float;
    ranged.flags = FieldFlags::Range;
    ranged.range_min = 10.0;
    ranged.range_max = 0.0;
    bad_range.fields.push_back(std::move(ranged));
    CHECK(registry().register_type(std::move(bad_range)).error == RegistrationError::InvalidRange);

    TypeInfo bad_enum;
    bad_enum.name = "__reflection_bad_enum";
    bad_enum.size = 3;
    bad_enum.alignment = 1;
    bad_enum.flags = TypeFlags::Enum;
    CHECK(registry().register_type(std::move(bad_enum)).error == RegistrationError::InvalidEnum);
}

TEST_CASE(reflection_duplicate_registration_is_idempotent) {
    const TypeInfo* type = registry().find_type("AllKinds");
    REQUIRE(type != nullptr);

    const usize before = registry().type_count();
    for (int iteration = 0; iteration < 128; ++iteration) {
        TypeInfo copy = *type;
        const RegistrationResult result = registry().register_type(std::move(copy));
        CHECK(result.ok());
        CHECK(result.type == type);
    }
    CHECK(registry().type_count() == before);
}

TEST_CASE(reflection_type_iteration_is_deterministic) {
    const std::vector<const TypeInfo*> first = registry().types();
    const std::vector<const TypeInfo*> second = registry().types();
    REQUIRE(first.size() == second.size());
    CHECK(!first.empty());
    CHECK(std::is_sorted(first.begin(), first.end(), [](const TypeInfo* left, const TypeInfo* right) {
        return left->name < right->name;
    }));
    for (usize index = 0; index < first.size(); ++index) {
        CHECK(first[index] == second[index]);
    }
}

TEST_CASE(reflection_lookup_is_thread_safe) {
    constexpr int thread_count = 8;
    constexpr int iterations = 2000;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(thread_count);

    for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
        threads.emplace_back([&failures] {
            for (int iteration = 0; iteration < iterations; ++iteration) {
                const TypeInfo* by_name = registry().find_type("AllKinds");
                const TypeInfo* by_id = registry().find_type(hash_type_name("AllKinds"));
                if (by_name == nullptr || by_name != by_id) {
                    ++failures;
                }
            }
            if (registry().type_count() == 0 || registry().types().empty()) {
                ++failures;
            }
        });
    }

    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(failures.load() == 0);
}

TEST_CASE(reflection_registration_is_thread_safe) {
    constexpr int thread_count = 8;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(thread_count);

    for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
        threads.emplace_back([thread_index, &failures] {
            TypeInfo type;
            type.name = std::string("__reflection_concurrent_") + std::to_string(thread_index);
            type.size = 4;
            type.alignment = 4;
            type.flags = TypeFlags::Struct;
            const RegistrationResult result = registry().register_type(std::move(type));
            if (!result.ok()) {
                ++failures;
            }
        });
    }

    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(failures.load() == 0);

    for (int thread_index = 0; thread_index < thread_count; ++thread_index) {
        const std::string name = std::string("__reflection_concurrent_") + std::to_string(thread_index);
        CHECK(registry().find_type(name) != nullptr);
    }
}

TEST_CASE(reflection_setters_reject_a_value_that_does_not_fit) {
    // A reflection setter is a public boundary for property panels, automation
    // bindings and serializer tables. Narrowing silently used to store 300 as 44 in
    // a u8 and -1 as 4294967295 in a u32, so the panel reported a value nobody
    // authored. Out-of-range input is refused and the member keeps its old value.
    AllKinds value;
    const TypeInfo* type = registry().find_type("AllKinds");
    REQUIRE(type != nullptr);
    const FieldInfo* int8_value = type->find_field("int8_value");
    const FieldInfo* uint8_value = type->find_field("uint8_value");
    const FieldInfo* uint16_value = type->find_field("uint16_value");
    const FieldInfo* int32_value = type->find_field("int32_value");
    const FieldInfo* uint32_value = type->find_field("uint32_value");
    const FieldInfo* uint64_value = type->find_field("uint64_value");
    const FieldInfo* float_value = type->find_field("float_value");
    REQUIRE(int8_value != nullptr);
    REQUIRE(uint8_value != nullptr);
    REQUIRE(uint16_value != nullptr);
    REQUIRE(int32_value != nullptr);
    REQUIRE(uint32_value != nullptr);
    REQUIRE(uint64_value != nullptr);
    REQUIRE(float_value != nullptr);

    value.uint8_value = 7u;
    CHECK(!set_int(&value, *uint8_value, 300));      // 300 does not fit a u8
    CHECK(value.uint8_value == 7u);                  // untouched
    CHECK(set_int(&value, *uint8_value, 255));       // the boundary itself fits
    CHECK(value.uint8_value == 255u);

    value.uint32_value = 11u;
    CHECK(!set_int(&value, *uint32_value, -1));      // no wrap to 4294967295
    CHECK(value.uint32_value == 11u);
    CHECK(set_int(&value, *uint32_value, 0));
    CHECK(value.uint32_value == 0u);

    value.int8_value = 5;
    CHECK(!set_int(&value, *int8_value, 128));
    CHECK(value.int8_value == 5);
    CHECK(set_int(&value, *int8_value, -128));
    CHECK(value.int8_value == -128);

    value.uint16_value = 65535u;
    CHECK(!set_uint64(&value, *uint16_value, 65536ull));
    CHECK(value.uint16_value == 65535u);
    CHECK(set_uint64(&value, *uint16_value, 65535ull));

    value.int32_value = 3;
    CHECK(!set_uint64(&value, *int32_value, 0x80000000ull)); // INT32_MAX + 1
    CHECK(value.int32_value == 3);

    value.uint64_value = 9u;
    CHECK(!set_int(&value, *uint64_value, -2));
    CHECK(value.uint64_value == 9u);
    CHECK(set_int(&value, *uint64_value, 0));
    CHECK(value.uint64_value == 0u);
    CHECK(set_uint64(&value, *uint64_value, 0xFFFFFFFFFFFFFFFFull)); // u64 -> u64 fits

    // A finite f64 beyond the f32 range saturates to infinity: refuse it too.
    value.float_value = 2.5f;
    CHECK(!set_float(&value, *float_value, 1.0e300));
    CHECK(value.float_value == 2.5f);
    CHECK(set_float(&value, *float_value, 0.5));
    CHECK(value.float_value == 0.5f);
    CHECK(set_float(&value, *float_value, std::numeric_limits<f64>::infinity()));
}

TEST_CASE(reflection_field_access_round_trip) {
    AllKinds value;
    const TypeInfo* type = registry().find_type("AllKinds");
    REQUIRE(type != nullptr);

    const FieldInfo* flag = type->find_field("flag");
    const FieldInfo* health = type->find_field("health");
    const FieldInfo* float_value = type->find_field("float_value");
    const FieldInfo* vec3_value = type->find_field("vec3_value");
    const FieldInfo* quat_value = type->find_field("quat_value");
    const FieldInfo* text = type->find_field("text");
    const FieldInfo* entity = type->find_field("entity");
    const FieldInfo* asset = type->find_field("asset");
    const FieldInfo* custom = type->find_field("custom");
    const FieldInfo* color = type->find_field("color");
    const FieldInfo* numbers = type->find_field("numbers");
    REQUIRE(flag != nullptr);
    REQUIRE(health != nullptr);
    REQUIRE(float_value != nullptr);
    REQUIRE(vec3_value != nullptr);
    REQUIRE(quat_value != nullptr);
    REQUIRE(text != nullptr);
    REQUIRE(entity != nullptr);
    REQUIRE(asset != nullptr);
    REQUIRE(custom != nullptr);
    REQUIRE(color != nullptr);
    REQUIRE(numbers != nullptr);

    bool bool_value = true;
    CHECK(get_bool(&value, *flag, bool_value));
    CHECK(!bool_value);
    CHECK(set_bool(&value, *flag, true));
    CHECK(get_bool(&value, *flag, bool_value));
    CHECK(bool_value);

    i64 int_value = 0;
    CHECK(set_int(&value, *health, 42));
    CHECK(get_int(&value, *health, int_value));
    CHECK(int_value == 42);
    CHECK(!get_bool(&value, *health, bool_value));

    f64 float_result = 0.0;
    CHECK(set_float(&value, *float_value, 1.5));
    CHECK(get_float(&value, *float_value, float_result));
    CHECK_NEAR(float_result, 1.5, 1.0e-6);

    CHECK(set_vec3(&value, *vec3_value, Vec3{1.0f, 2.0f, 3.0f}));
    Vec3 vec3_result{};
    CHECK(get_vec3(&value, *vec3_value, vec3_result));
    CHECK_NEAR(vec3_result.x, 1.0, 1.0e-6);
    CHECK_NEAR(vec3_result.y, 2.0, 1.0e-6);
    CHECK_NEAR(vec3_result.z, 3.0, 1.0e-6);

    const Quat expected_quat = Quat::from_axis_angle(Vec3::unit_y(), 0.75f);
    CHECK(set_quat(&value, *quat_value, expected_quat));
    Quat quat_result{};
    CHECK(get_quat(&value, *quat_value, quat_result));
    CHECK_NEAR(quat_result.x, expected_quat.x, 1.0e-6);
    CHECK_NEAR(quat_result.y, expected_quat.y, 1.0e-6);
    CHECK_NEAR(quat_result.z, expected_quat.z, 1.0e-6);
    CHECK_NEAR(quat_result.w, expected_quat.w, 1.0e-6);

    CHECK(set_string(&value, *text, "hello reflection"));
    std::string text_result;
    CHECK(get_string(&value, *text, text_result));
    CHECK(text_result == "hello reflection");

    CHECK(set_uint64(&value, *entity, 12345));
    u64 uint_result = 0;
    CHECK(get_uint64(&value, *entity, uint_result));
    CHECK(uint_result == 12345);

    CHECK(set_uint64(&value, *asset, 0xABCDEF0123456789ull));
    CHECK(get_uint64(&value, *asset, uint_result));
    CHECK(uint_result == 0xABCDEF0123456789ull);

    CHECK(set_uint64(&value, *color, 7));
    CHECK(get_uint64(&value, *color, uint_result));
    CHECK(uint_result == 7);

    auto* custom_pointer = static_cast<CustomBlob*>(field_address(&value, *custom));
    REQUIRE(custom_pointer != nullptr);
    CHECK(custom_pointer == &value.custom);
    custom_pointer->tag = 99;
    CHECK(value.custom.tag == 99);

    const auto* number_pointer = static_cast<const i32*>(field_address(&value, *numbers));
    REQUIRE(number_pointer != nullptr);
    CHECK(number_pointer[0] == 1);
    CHECK(number_pointer[1] == 2);
    CHECK(number_pointer[2] == 3);

    CHECK(!get_bool(nullptr, *flag, bool_value));
    CHECK(!get_bool(&value, *health, bool_value));
}

TEST_CASE(reflection_field_access_rejects_size_mismatch) {
    // FieldAccess is also a public boundary for hand-written serializer tables and generated
    // mirrors, not only for descriptors produced by TypeBuilder. A descriptor whose size
    // disagrees with its kind must be rejected; otherwise the accessor reads or writes past the
    // member it names.
    alignas(8) std::array<u8, 16> object{};
    object.fill(0x5a);

    FieldInfo field = raw_field("value", 0, 1, 1);
    field.kind = FieldKind::Int32;
    i64 int_value = 0;
    CHECK(!get_int(object.data(), field, int_value));
    CHECK(!set_int(object.data(), field, 0x7fffffff));

    field.kind = FieldKind::UInt64;
    field.size = 1;
    u64 uint_value = 0;
    CHECK(!get_uint64(object.data(), field, uint_value));
    CHECK(!set_uint64(object.data(), field, 0xFFFFFFFFFFFFFFFFull));

    field.kind = FieldKind::Float;
    field.size = 1;
    f64 float_value = 0.0;
    CHECK(!get_float(object.data(), field, float_value));
    CHECK(!set_float(object.data(), field, 1.0));

    for (const u8 byte : object) {
        CHECK(byte == 0x5a);
    }

    // The well-formed sizes still work through the same descriptor type.
    field.kind = FieldKind::UInt32;
    field.size = 4;
    CHECK(set_uint64(object.data(), field, 0x11223344u));
    CHECK(get_int(object.data(), field, int_value));
    CHECK(int_value == 0x11223344);
}

TEST_CASE(reflection_field_iteration_hooks) {
    AllKinds value;
    const TypeInfo* type = registry().find_type("AllKinds");
    REQUIRE(type != nullptr);

    VisitCounts all_counts;
    const usize all_visited = visit_fields(*type, &value, &all_counts, count_field);
    CHECK(all_visited == type->fields.size());
    CHECK(all_counts.all == type->fields.size());
    CHECK(all_counts.saw_health);

    usize expected_serialized = 0;
    usize expected_editor = 0;
    for (const FieldInfo& field : type->fields) {
        if (field.has_flag(FieldFlags::Serialize)) {
            ++expected_serialized;
        }
        if (field.has_flag(FieldFlags::Editor)) {
            ++expected_editor;
        }
    }
    CHECK(all_counts.serialized == expected_serialized);
    CHECK(all_counts.editor == expected_editor);

    VisitCounts serialized_counts;
    const usize serialized_visited =
        visit_fields(*type, &value, &serialized_counts, count_field, FieldFlags::Serialize);
    CHECK(serialized_visited == expected_serialized);
    CHECK(serialized_counts.serialized == expected_serialized);

    VisitCounts editor_counts;
    const usize editor_visited = visit_fields(*type, &value, &editor_counts, count_field, FieldFlags::Editor);
    CHECK(editor_visited == expected_editor);
    CHECK(editor_counts.editor == expected_editor);

    const AllKinds& const_value = value;
    VisitCounts const_counts;
    const usize const_visited =
        visit_fields(*type, static_cast<const void*>(&const_value), &const_counts, count_const_field);
    CHECK(const_visited == type->fields.size());
    CHECK(const_counts.saw_health);

    usize template_visited = 0;
    const usize template_count =
        for_each_field(*type, &value, [&template_visited](const FieldInfo&, void*) { ++template_visited; });
    CHECK(template_count == type->fields.size());
    CHECK(template_visited == type->fields.size());
}

namespace {

// Minimal well-formed descriptor for the rebind cases. No fields, no base,
// one category flag: validation accepts it and the schema hash is stable.
TypeInfo plain_rebind_type(std::string name, TypeId id = kInvalidTypeId,
                           TypeFlags flags = TypeFlags::Struct) {
    TypeInfo type;
    type.name = std::move(name);
    type.id = id;
    type.size = 4;
    type.alignment = 4;
    type.flags = flags;
    return type;
}

TypeId unused_rebind_id(TypeId seed) {
    TypeId id = seed;
    while (registry().find_type(id) != nullptr) {
        ++id;
    }
    return id;
}

} // namespace



// ordinary register_type() path used by the gameplay registration chain.

TEST_CASE(reflection_rebind_normal_rename_drops_old_bindings) {
    const std::string old_name = "__rebind_normal_old";
    const std::string new_name = "__rebind_normal_new";
    const TypeId old_id = hash_type_name(old_name);
    const TypeId new_id = hash_type_name(new_name);

    const RegistrationResult original = registry().register_type(plain_rebind_type(old_name, old_id));
    REQUIRE(original.ok());
    const TypeInfo* old_pointer = original.type;

    const RegistrationResult rebound =
        registry().register_type_rebind(plain_rebind_type(new_name, new_id), old_pointer);
    REQUIRE(rebound.ok());
    const TypeInfo* new_pointer = rebound.type;

    CHECK(registry().find_type(old_name) == nullptr);
    CHECK(registry().find_type(old_id) == nullptr);
    CHECK(registry().find_type(new_name) == new_pointer);
    CHECK(registry().find_type(new_id) == new_pointer);
    CHECK(new_pointer != nullptr);

    // Enums go through the same registry, so the coupled rules apply to them too.
    const std::string old_enum = "__rebind_normal_old_enum";
    const std::string new_enum = "__rebind_normal_new_enum";
    TypeInfo enum_type;
    enum_type.name = old_enum;
    enum_type.size = 1;
    enum_type.alignment = 1;
    enum_type.flags = TypeFlags::Enum;
    enum_type.enumerators.push_back(EnumEntry{"First", 1});
    const RegistrationResult enum_registered = registry().register_type(enum_type);
    REQUIRE(enum_registered.ok());
    const TypeInfo* enum_pointer = enum_registered.type;

    enum_type.name = new_enum;
    const RegistrationResult enum_rebound = registry().register_type_rebind(enum_type, enum_pointer);
    REQUIRE(enum_rebound.ok());
    CHECK(registry().find_type(old_enum) == nullptr);
    CHECK(registry().find_type(hash_type_name(old_enum)) == nullptr);
    CHECK(registry().find_type(new_enum) == enum_rebound.type);
    CHECK(registry().find_type(hash_type_name(new_enum)) == enum_rebound.type);
}

TEST_CASE(reflection_rebind_retirement_drops_live_owner_bindings) {
    const std::string name = "__rebind_retire_name";
    const TypeId owner_id = hash_type_name(name);
    const RegistrationResult first = registry().register_type(plain_rebind_type(name, owner_id));
    REQUIRE(first.ok());
    const TypeInfo* retired = first.type;

    const TypeId incoming_id = unused_rebind_id(owner_id + 0x1000ull);
    const RegistrationResult second =
        registry().register_type_rebind(plain_rebind_type(name, incoming_id), nullptr);
    REQUIRE(second.ok());

    CHECK(registry().find_type(name) == second.type);
    CHECK(registry().find_type(retired->id) == nullptr);
    CHECK(registry().find_type(incoming_id) == second.type);
    CHECK(second.type->id == incoming_id);

    // A native/builtin owner is never renamed or duplicated: its lookups stay.
    const std::string native_name = "__rebind_retire_native";
    const TypeId native_id = hash_type_name(native_name);
    const RegistrationResult native_registered = registry().register_type(
        plain_rebind_type(native_name, native_id, TypeFlags::Struct | TypeFlags::Native));
    REQUIRE(native_registered.ok());
    const TypeInfo* native = native_registered.type;

    const RegistrationResult blocked = registry().register_type_rebind(
        plain_rebind_type(native_name, unused_rebind_id(native_id + 0x2000ull)), nullptr);
    CHECK(!blocked.ok());
    CHECK(registry().find_type(native_name) == native);
    CHECK(registry().find_type(native_id) == native);
}

TEST_CASE(reflection_rebind_same_type_is_no_op) {
    const std::string name = "__rebind_idempotent";
    const RegistrationResult original = registry().register_type(plain_rebind_type(name));
    REQUIRE(original.ok());
    const TypeInfo* bound = original.type;

    const usize count_before = registry().type_count();
    const TypeInfo* unrelated = registry().find_type("AllKinds");
    REQUIRE(unrelated != nullptr);
    CHECK(registry().find_type(unrelated->id) == unrelated);

    // Same descriptor with and without an explicit previous pointer.
    const RegistrationResult with_previous = registry().register_type_rebind(plain_rebind_type(name), bound);
    REQUIRE(with_previous.ok());
    CHECK(with_previous.type == bound);
    const RegistrationResult without_previous =
        registry().register_type_rebind(plain_rebind_type(name), nullptr);
    REQUIRE(without_previous.ok());
    CHECK(without_previous.type == bound);

    CHECK(registry().type_count() == count_before);
    CHECK(registry().find_type(name) == bound);
    CHECK(registry().find_type(bound->id) == bound);
    CHECK(registry().find_type("AllKinds") == unrelated);
    CHECK(registry().find_type(unrelated->id) == unrelated);
}

TEST_CASE(reflection_ordinary_registration_keeps_opt_out_parity) {
    const std::string name = "__rebind_parity_duplicate";
    const RegistrationResult first = registry().register_type(plain_rebind_type(name));
    REQUIRE(first.ok());

    TypeInfo different_layout = plain_rebind_type(name);
    different_layout.size = 8;
    CHECK(registry().register_type(std::move(different_layout)).error == RegistrationError::DuplicateType);
    CHECK(registry().find_type(name) == first.type);

    const TypeId collision_id = unused_rebind_id(hash_type_name("__rebind_parity_collision_seed"));
    const RegistrationResult id_owner =
        registry().register_type(plain_rebind_type("__rebind_parity_id_a", collision_id));
    REQUIRE(id_owner.ok());
    const RegistrationResult collision =
        registry().register_type(plain_rebind_type("__rebind_parity_id_b", collision_id));
    CHECK(collision.error == RegistrationError::TypeIdCollision);
    CHECK(collision.type == nullptr);
    CHECK(registry().find_type(collision_id) == id_owner.type);

    // An exact repeat still takes the ordinary idempotent path.
    const RegistrationResult repeat = registry().register_type(plain_rebind_type(name));
    CHECK(repeat.ok());
    CHECK(repeat.type == first.type);
}

TEST_CASE(reflection_rebind_preserves_type_info_pointers) {
    const std::string old_name = "__rebind_stability_old";
    const std::string new_name = "__rebind_stability_new";
    const RegistrationResult first = registry().register_type(plain_rebind_type(old_name));
    REQUIRE(first.ok());
    const TypeInfo* captured = first.type;
    const std::string captured_name = captured->name;
    const u32 captured_size = captured->size;
    const usize count_before = registry().type_count();

    const RegistrationResult second = registry().register_type_rebind(plain_rebind_type(new_name), captured);
    REQUIRE(second.ok());

    CHECK(registry().find_type(old_name) == nullptr);
    CHECK(captured->name == captured_name);
    CHECK(captured->size == captured_size);
    CHECK(captured->id == hash_type_name(old_name));
    CHECK(registry().type_count() >= count_before);
    CHECK(registry().type_count() == count_before + 1);

    // A second rebind only adds a descriptor; ownership never shrinks.
    const usize count_mid = registry().type_count();
    const RegistrationResult third = registry().register_type_rebind(plain_rebind_type(new_name), nullptr);
    REQUIRE(third.ok());
    CHECK(registry().type_count() >= count_mid);
    CHECK(registry().types().size() == registry().type_count());
    CHECK(captured->name == captured_name);
}
