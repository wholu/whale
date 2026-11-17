#include "whale/material/MaterialParameterCollection.h"

#include <algorithm>
#include <cstring>

namespace whale::material {
namespace {

[[nodiscard]] bool name_in_use(const std::vector<CollectionParameter>& scalars,
                               const std::vector<CollectionParameter>& vectors,
                               std::string_view name) {
    const auto matches = [name](const CollectionParameter& entry) { return entry.name == name; };
    return std::any_of(scalars.begin(), scalars.end(), matches) ||
           std::any_of(vectors.begin(), vectors.end(), matches);
}

} // namespace

int MaterialCollectionDesc::scalar_index(std::string_view parameter_name) const {
    for (usize index = 0; index < scalar_names.size(); ++index) {
        if (scalar_names[index] == parameter_name) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

int MaterialCollectionDesc::vector_index(std::string_view parameter_name) const {
    for (usize index = 0; index < vector_names.size(); ++index) {
        if (vector_names[index] == parameter_name) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

ParameterCollection::ParameterCollection(std::string name, u64 id) : name_(std::move(name)), id_(id) {}

void ParameterCollection::bump(bool layout_changed) {
    ++version_;
    if (layout_changed) {
        ++layout_generation_;
    }
}

bool ParameterCollection::add_scalar(std::string_view parameter_name, f32 default_value) {
    if (parameter_name.empty() || name_in_use(scalars_, vectors_, parameter_name)) {
        return false;
    }
    if (scalars_.size() >= kMaxCollectionScalars) {
        return false;
    }
    scalars_.push_back(CollectionParameter{std::string(parameter_name),
                                           Vec4{default_value, 0.0f, 0.0f, 0.0f}});
    bump(true);
    return true;
}

bool ParameterCollection::add_vector(std::string_view parameter_name, const Vec4& default_value) {
    if (parameter_name.empty() || name_in_use(scalars_, vectors_, parameter_name)) {
        return false;
    }
    if (vectors_.size() >= kMaxCollectionVectors) {
        return false;
    }
    vectors_.push_back(CollectionParameter{std::string(parameter_name), default_value});
    bump(true);
    return true;
}

bool ParameterCollection::remove_scalar(std::string_view parameter_name) {
    const auto before = scalars_.size();
    std::erase_if(scalars_, [parameter_name](const CollectionParameter& entry) {
        return entry.name == parameter_name;
    });
    if (scalars_.size() == before) {
        return false;
    }
    bump(true);
    return true;
}

bool ParameterCollection::remove_vector(std::string_view parameter_name) {
    const auto before = vectors_.size();
    std::erase_if(vectors_, [parameter_name](const CollectionParameter& entry) {
        return entry.name == parameter_name;
    });
    if (vectors_.size() == before) {
        return false;
    }
    bump(true);
    return true;
}

bool ParameterCollection::set_scalar(std::string_view parameter_name, f32 value) {
    const int index = scalar_index(parameter_name);
    if (index < 0) {
        return false;
    }
    scalars_[static_cast<usize>(index)].value = Vec4{value, 0.0f, 0.0f, 0.0f};
    bump(false);
    return true;
}

bool ParameterCollection::set_vector(std::string_view parameter_name, const Vec4& value) {
    const int index = vector_index(parameter_name);
    if (index < 0) {
        return false;
    }
    vectors_[static_cast<usize>(index)].value = value;
    bump(false);
    return true;
}

const CollectionParameter* ParameterCollection::find_scalar(std::string_view parameter_name) const {
    const int index = scalar_index(parameter_name);
    return index < 0 ? nullptr : &scalars_[static_cast<usize>(index)];
}

const CollectionParameter* ParameterCollection::find_vector(std::string_view parameter_name) const {
    const int index = vector_index(parameter_name);
    return index < 0 ? nullptr : &vectors_[static_cast<usize>(index)];
}

int ParameterCollection::scalar_index(std::string_view parameter_name) const {
    for (usize index = 0; index < scalars_.size(); ++index) {
        if (scalars_[index].name == parameter_name) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

int ParameterCollection::vector_index(std::string_view parameter_name) const {
    for (usize index = 0; index < vectors_.size(); ++index) {
        if (vectors_[index].name == parameter_name) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

CollectionLayout ParameterCollection::layout() const {
    CollectionLayout layout;
    layout.scalar_count = static_cast<u32>(scalars_.size());
    layout.vector_count = static_cast<u32>(vectors_.size());
    layout.scalar_vector_count = (layout.scalar_count + 3u) / 4u;
    // One vec4 is always reserved for the scalar array in generated source, so the vector array
    // offset is stable even for a collection that declares only vectors.
    layout.vector_offset =
        (layout.scalar_vector_count == 0 ? 1u : layout.scalar_vector_count) * 16u;
    return layout;
}

u64 ParameterCollection::content_hash() const {
    u64 hash = hash_string(kMaterialHashOffset, "whale.material.collection.v1");
    hash = hash_u64(hash, id_);
    hash = hash_string(hash, name_);
    hash = hash_u32(hash, version_);
    hash = hash_u32(hash, layout_generation_);
    hash = hash_u64(hash, scalars_.size());
    for (const CollectionParameter& entry : scalars_) {
        hash = hash_string(hash, entry.name);
        hash = hash_f32(hash, entry.value.x);
    }
    hash = hash_u64(hash, vectors_.size());
    for (const CollectionParameter& entry : vectors_) {
        hash = hash_string(hash, entry.name);
        hash = hash_f32(hash, entry.value.x);
        hash = hash_f32(hash, entry.value.y);
        hash = hash_f32(hash, entry.value.z);
        hash = hash_f32(hash, entry.value.w);
    }
    return hash;
}

MaterialCollectionDesc ParameterCollection::describe() const {
    MaterialCollectionDesc desc;
    desc.id = id_;
    desc.name = name_;
    desc.layout = layout();
    desc.content_hash = content_hash();
    desc.scalar_names.reserve(scalars_.size());
    for (const CollectionParameter& entry : scalars_) {
        desc.scalar_names.push_back(entry.name);
    }
    desc.vector_names.reserve(vectors_.size());
    for (const CollectionParameter& entry : vectors_) {
        desc.vector_names.push_back(entry.name);
    }
    return desc;
}

std::vector<u8> ParameterCollection::build_block() const {
    std::vector<u8> block(kParameterCollectionBlockBytes, 0);
    const CollectionLayout collection_layout = layout();
    if (collection_layout.bytes() > kParameterCollectionBlockBytes) {
        return block;
    }
    for (usize index = 0; index < scalars_.size(); ++index) {
        const u32 offset = collection_layout.scalar_field_offset(static_cast<u32>(index));
        std::memcpy(block.data() + offset, &scalars_[index].value.x, sizeof(f32));
    }
    for (usize index = 0; index < vectors_.size(); ++index) {
        const u32 offset = collection_layout.vector_field_offset(static_cast<u32>(index));
        std::memcpy(block.data() + offset, &vectors_[index].value.x, sizeof(f32) * 4u);
    }
    return block;
}

} // namespace whale::material
