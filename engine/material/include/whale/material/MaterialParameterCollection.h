#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/material/MaterialHash.h"

namespace whale::material {

// A collection is one 4 KB std140 block shared by every material that binds it. Scalars are packed
// four per vec4 (index i -> scalars[i/4][i%4]); vectors follow, 16 bytes each. Editing any entry
// bumps the version and content hash, which invalidates dependent compiled materials.
inline constexpr u32 kParameterCollectionBlockBytes = 4096;
inline constexpr u32 kMaxCollectionScalars = 128;
inline constexpr u32 kMaxCollectionVectors = 128;

struct CollectionLayout {
    u32 scalar_count = 0;
    u32 vector_count = 0;
    u32 scalar_vector_count = 0;
    u32 vector_offset = 0;

    [[nodiscard]] u32 scalar_field_offset(u32 index) const {
        return (index / 4u) * 16u + (index % 4u) * 4u;
    }
    [[nodiscard]] u32 vector_field_offset(u32 index) const {
        return vector_offset + index * 16u;
    }
    [[nodiscard]] u32 bytes() const { return vector_offset + vector_count * 16u; }
};

struct CollectionParameter {
    std::string name;
    Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
};

// A snapshot the compiler consumes. Content hash covers live values as well as declarations, so a
// value edit invalidates dependents exactly like a rename or reorder.
struct MaterialCollectionDesc {
    u64 id = 0;
    std::string name;
    CollectionLayout layout;
    u64 content_hash = 0;
    std::vector<std::string> scalar_names;
    std::vector<std::string> vector_names;

    [[nodiscard]] int scalar_index(std::string_view parameter_name) const;
    [[nodiscard]] int vector_index(std::string_view parameter_name) const;
};

class ParameterCollection {
public:
    explicit ParameterCollection(std::string name, u64 id = 0);

    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] u64 id() const { return id_; }
    void set_id(u64 id) { id_ = id; }

    // False for an empty/duplicate name or a budget overflow. Names must be unique across both
    // kinds because a graph node's (collection, name) pair resolves one value.
    bool add_scalar(std::string_view parameter_name, f32 default_value);
    bool add_vector(std::string_view parameter_name, const Vec4& default_value);
    bool remove_scalar(std::string_view parameter_name);
    bool remove_vector(std::string_view parameter_name);

    // False when the name is not declared; values are never created implicitly.
    bool set_scalar(std::string_view parameter_name, f32 value);
    bool set_vector(std::string_view parameter_name, const Vec4& value);

    [[nodiscard]] const CollectionParameter* find_scalar(std::string_view parameter_name) const;
    [[nodiscard]] const CollectionParameter* find_vector(std::string_view parameter_name) const;
    [[nodiscard]] int scalar_index(std::string_view parameter_name) const;
    [[nodiscard]] int vector_index(std::string_view parameter_name) const;
    [[nodiscard]] const std::vector<CollectionParameter>& scalars() const { return scalars_; }
    [[nodiscard]] const std::vector<CollectionParameter>& vectors() const { return vectors_; }

    [[nodiscard]] u32 version() const { return version_; }
    [[nodiscard]] u32 layout_generation() const { return layout_generation_; }
    [[nodiscard]] CollectionLayout layout() const;
    [[nodiscard]] u64 content_hash() const;
    [[nodiscard]] MaterialCollectionDesc describe() const;

    // std140 bytes ready for the collection UBO. Always exactly 4096 bytes.
    [[nodiscard]] std::vector<u8> build_block() const;

private:
    void bump(bool layout_changed);

    std::string name_;
    u64 id_ = 0;
    std::vector<CollectionParameter> scalars_;
    std::vector<CollectionParameter> vectors_;
    u32 version_ = 1;
    u32 layout_generation_ = 1;
};

} // namespace whale::material
