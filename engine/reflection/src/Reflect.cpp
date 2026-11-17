#include "whale/reflection/Reflect.h"

#include <utility>

namespace whale::reflection {

FieldInfo make_field_info(std::string name, usize offset, usize size, usize alignment, FieldKind kind,
                          FieldOptions options) {
    FieldInfo info;
    info.name = std::move(name);
    info.type_name = std::move(options.type_name);
    info.offset = static_cast<u32>(offset);
    info.size = static_cast<u32>(size);
    info.alignment = static_cast<u32>(alignment);
    info.element_count = options.element_count == 0 ? 1 : options.element_count;
    info.kind = kind;
    info.flags = options.flags;
    info.range_min = options.range_min;
    info.range_max = options.range_max;
    return info;
}

TypeBuilder::TypeBuilder(std::string name, usize size, usize alignment, TypeFlags flags)
    : name_(std::move(name)), size_(static_cast<u32>(size)), alignment_(static_cast<u32>(alignment)),
      flags_(flags) {}

TypeBuilder& TypeBuilder::id(TypeId value) noexcept {
    id_ = value;
    return *this;
}

TypeBuilder& TypeBuilder::flags(TypeFlags value) noexcept {
    if ((static_cast<u32>(value) & static_cast<u32>(kTypeCategoryMask)) != 0) {
        flags_ = static_cast<TypeFlags>(static_cast<u32>(flags_) & ~static_cast<u32>(kTypeCategoryMask));
    }
    flags_ |= value;
    return *this;
}

TypeBuilder& TypeBuilder::base(std::string_view name) {
    base_name_ = std::string(name);
    base_id_ = hash_type_name(name);
    return *this;
}

TypeBuilder& TypeBuilder::base(TypeId id, std::string_view name) {
    base_id_ = id;
    base_name_ = std::string(name);
    return *this;
}

TypeBuilder& TypeBuilder::enumerator(std::string name, i64 value) {
    enumerators_.push_back(EnumEntry{std::move(name), value});
    return *this;
}

TypeBuilder& TypeBuilder::enumerators(std::initializer_list<EnumEntry> entries) {
    for (const EnumEntry& entry : entries) {
        enumerators_.push_back(entry);
    }
    return *this;
}

TypeBuilder& TypeBuilder::enumerators(std::vector<EnumEntry> entries) {
    enumerators_ = std::move(entries);
    return *this;
}

TypeBuilder& TypeBuilder::add_field(FieldInfo field) {
    fields_.push_back(std::move(field));
    return *this;
}

TypeInfo TypeBuilder::build() const {
    TypeInfo info;
    info.id = id_ == kInvalidTypeId ? hash_type_name(name_) : id_;
    info.name = name_;
    info.size = size_;
    info.alignment = alignment_;
    info.flags = flags_;
    info.base_id = base_id_;
    info.base_name = base_name_;
    info.fields = fields_;
    info.enumerators = enumerators_;
    info.schema_hash = compute_schema_hash(info);
    return info;
}

const TypeInfo* register_type_or_log(TypeBuilder builder) {
    RegistrationResult result = registry().register_type(builder.build());
    if (!result) {
        WHALE_LOG_ERROR("reflection", "{}: {}", registration_error_name(result.error), result.message);
        return nullptr;
    }
    return result.type;
}

} // namespace whale::reflection
