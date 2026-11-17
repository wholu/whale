#include "whale/material/MaterialInstance.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace whale::material {
namespace {

[[nodiscard]] u32 parameter_rank(NodeKind kind) {
    switch (kind) {
    case NodeKind::ScalarParameter: return 0;
    case NodeKind::VectorParameter: return 1;
    case NodeKind::TextureParameter: return 2;
    default: return 3;
    }
}

[[nodiscard]] std::vector<MaterialParameter> collect_authored_parameters(const MaterialGraph& graph) {
    struct Candidate {
        NodeId node = kInvalidNode;
        NodeKind kind = NodeKind::ScalarParameter;
        ValueType type = ValueType::Scalar;
        std::string name;
        Vec4 value;
    };
    std::vector<Candidate> candidates;
    for (const Node& node : graph.nodes()) {
        if (node.kind != NodeKind::ScalarParameter && node.kind != NodeKind::VectorParameter &&
            node.kind != NodeKind::TextureParameter) {
            continue;
        }
        if (node.name.empty()) {
            continue;
        }
        ValueType type = ValueType::Scalar;
        if (node.kind == NodeKind::VectorParameter) {
            type = node.value_type;
            if (type != ValueType::Vector2 && type != ValueType::Vector3 && type != ValueType::Vector4) {
                continue;
            }
        } else if (node.kind == NodeKind::TextureParameter) {
            type = ValueType::Texture;
        }
        candidates.push_back(Candidate{node.id, node.kind, type, node.name, node.value});
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) {
                         const u32 rank_a = parameter_rank(a.kind);
                         const u32 rank_b = parameter_rank(b.kind);
                         if (rank_a != rank_b) {
                             return rank_a < rank_b;
                         }
                         if (a.name != b.name) {
                             return a.name < b.name;
                         }
                         return a.node < b.node;
                     });

    std::vector<MaterialParameter> parameters;
    std::map<std::string, ValueType> declared;
    for (const Candidate& candidate : candidates) {
        if (!declared.emplace(candidate.name, candidate.type).second) {
            continue;
        }
        MaterialParameter parameter;
        parameter.name = candidate.name;
        parameter.type = candidate.type;
        parameter.default_value =
            candidate.type == ValueType::Scalar ? Vec4{candidate.value.x, 0.0f, 0.0f, 0.0f}
                                                : candidate.value;
        parameters.push_back(std::move(parameter));
    }

    u32 scalar_slot = 0;
    u32 vector_slot = 0;
    u32 texture_slot = 0;
    for (MaterialParameter& parameter : parameters) {
        if (parameter.type == ValueType::Scalar) {
            parameter.slot = scalar_slot++;
            parameter.offset = kMaterialHeaderBytes + (parameter.slot / 4u) * 16u +
                               (parameter.slot % 4u) * 4u;
        } else if (parameter.type == ValueType::Texture) {
            parameter.slot = texture_slot++;
            parameter.binding = parameter.slot + 1u;
        } else {
            parameter.slot = vector_slot++;
        }
    }
    const u32 scalar_vectors = (scalar_slot + 3u) / 4u;
    const u32 vector_base = kMaterialHeaderBytes + (scalar_vectors == 0 ? 1u : scalar_vectors) * 16u;
    for (MaterialParameter& parameter : parameters) {
        if (parameter.type != ValueType::Scalar && parameter.type != ValueType::Texture) {
            parameter.offset = vector_base + parameter.slot * 16u;
        }
    }
    return parameters;
}

} // namespace

MaterialDefinition::MaterialDefinition(std::string name, MaterialGraph graph)
    : name_(std::move(name)), graph_(std::move(graph)) {
    refresh_parameters();
    refresh_switch_manifest();
}

void MaterialDefinition::refresh_parameters() {
    authored_ = collect_authored_parameters(graph_);
}

void MaterialDefinition::refresh_switch_manifest() {
    switches_ = SwitchManifest::from_graph(graph_, nullptr);
}

const MaterialParameter* MaterialDefinition::parameter(std::string_view name) const {
    const auto found = std::find_if(authored_.begin(), authored_.end(),
                                    [name](const MaterialParameter& parameter) {
                                        return parameter.name == name;
                                    });
    return found == authored_.end() ? nullptr : &*found;
}

bool MaterialDefinition::apply_compile_result(MaterialCompileResult&& result) {
    diagnostics_ = std::move(result.diagnostics);
    if (!result.success) {
        stale_ = true;
        return false;
    }
    last_good_ = std::make_unique<MaterialPlan>(std::move(result.plan));
    stale_ = false;
    refresh_parameters();
    refresh_switch_manifest();
    return true;
}

u64 MaterialDefinition::source_hash() const {
    return last_good_ == nullptr ? 0 : last_good_->source_hash;
}

u64 MaterialDefinition::artifact_key() const {
    return last_good_ == nullptr ? 0 : last_good_->artifact_key;
}

MaterialInstance::MaterialInstance(std::string name, MaterialDefinition& root)
    : name_(std::move(name)), root_(&root) {}

MaterialInstance::MaterialInstance(std::string name, MaterialInstance& parent)
    : name_(std::move(name)), root_(&parent.root()), parent_(&parent) {}

u32 MaterialInstance::depth() const {
    u32 result = 1;
    for (const MaterialInstance* cursor = parent_; cursor != nullptr; cursor = cursor->parent_) {
        ++result;
    }
    return result;
}

bool MaterialInstance::set_parent(MaterialInstance& parent) {
    if (&parent == this) {
        return false;
    }
    for (const MaterialInstance* cursor = &parent; cursor != nullptr; cursor = cursor->parent_) {
        if (cursor == this) {
            return false;
        }
    }
    if (parent.depth() + 1 > kMaxMaterialInstanceDepth) {
        return false;
    }
    parent_ = &parent;
    root_ = &parent.root();
    return true;
}

bool MaterialInstance::declares_scalar(std::string_view name) const {
    const MaterialParameter* parameter = root_->parameter(name);
    return parameter != nullptr && parameter->type == ValueType::Scalar;
}

bool MaterialInstance::declares_vector(std::string_view name) const {
    const MaterialParameter* parameter = root_->parameter(name);
    return parameter != nullptr &&
           (parameter->type == ValueType::Vector2 || parameter->type == ValueType::Vector3 ||
            parameter->type == ValueType::Vector4);
}

bool MaterialInstance::declares_texture(std::string_view name) const {
    const MaterialParameter* parameter = root_->parameter(name);
    return parameter != nullptr && parameter->type == ValueType::Texture;
}

bool MaterialInstance::declares_switch(std::string_view name) const {
    return root_->switch_manifest().find(name) != nullptr;
}

const ScalarOverride* MaterialInstance::find_scalar_override(std::string_view name) const {
    const auto found = std::find_if(scalars_.begin(), scalars_.end(),
                                    [name](const ScalarOverride& entry) { return entry.name == name; });
    return found == scalars_.end() ? nullptr : &*found;
}

const VectorOverride* MaterialInstance::find_vector_override(std::string_view name) const {
    const auto found = std::find_if(vectors_.begin(), vectors_.end(),
                                    [name](const VectorOverride& entry) { return entry.name == name; });
    return found == vectors_.end() ? nullptr : &*found;
}

const TextureOverride* MaterialInstance::find_texture_override(std::string_view name) const {
    const auto found = std::find_if(textures_.begin(), textures_.end(),
                                    [name](const TextureOverride& entry) { return entry.name == name; });
    return found == textures_.end() ? nullptr : &*found;
}

bool MaterialInstance::set_scalar(std::string_view parameter_name, f32 value) {
    if (!declares_scalar(parameter_name)) {
        return false;
    }
    for (ScalarOverride& entry : scalars_) {
        if (entry.name == parameter_name) {
            entry.value = value;
            entry.enabled = true;
            return true;
        }
    }
    scalars_.push_back(ScalarOverride{std::string(parameter_name), value, true});
    return true;
}

bool MaterialInstance::set_vector(std::string_view parameter_name, const Vec4& value) {
    if (!declares_vector(parameter_name)) {
        return false;
    }
    for (VectorOverride& entry : vectors_) {
        if (entry.name == parameter_name) {
            entry.value = value;
            entry.enabled = true;
            return true;
        }
    }
    vectors_.push_back(VectorOverride{std::string(parameter_name), value, true});
    return true;
}

bool MaterialInstance::set_texture(std::string_view parameter_name, u64 texture) {
    if (!declares_texture(parameter_name)) {
        return false;
    }
    for (TextureOverride& entry : textures_) {
        if (entry.name == parameter_name) {
            entry.texture = texture;
            entry.enabled = true;
            return true;
        }
    }
    textures_.push_back(TextureOverride{std::string(parameter_name), texture, true});
    return true;
}

bool MaterialInstance::set_override_enabled(std::string_view parameter_name, bool enabled) {
    for (ScalarOverride& entry : scalars_) {
        if (entry.name == parameter_name) {
            entry.enabled = enabled;
            return true;
        }
    }
    for (VectorOverride& entry : vectors_) {
        if (entry.name == parameter_name) {
            entry.enabled = enabled;
            return true;
        }
    }
    for (TextureOverride& entry : textures_) {
        if (entry.name == parameter_name) {
            entry.enabled = enabled;
            return true;
        }
    }
    return false;
}

bool MaterialInstance::remove_override(std::string_view parameter_name) {
    const auto matches = [parameter_name](const auto& entry) { return entry.name == parameter_name; };
    const usize before = scalars_.size() + vectors_.size() + textures_.size();
    std::erase_if(scalars_, matches);
    std::erase_if(vectors_, matches);
    std::erase_if(textures_, matches);
    return scalars_.size() + vectors_.size() + textures_.size() != before;
}

ResolvedValue MaterialInstance::resolve_scalar(std::string_view name) const {
    if (const ScalarOverride* entry = find_scalar_override(name); entry != nullptr) {
        if (entry->enabled) {
            return ResolvedValue{true, Vec4{entry->value, 0.0f, 0.0f, 0.0f}, name_};
        }
    }
    if (parent_ != nullptr) {
        return parent_->resolve_scalar(name);
    }
    const MaterialParameter* parameter = root_->parameter(name);
    if (parameter == nullptr || parameter->type != ValueType::Scalar) {
        return ResolvedValue{};
    }
    return ResolvedValue{true, parameter->default_value, root_->name()};
}

ResolvedValue MaterialInstance::resolve_vector(std::string_view name) const {
    if (const VectorOverride* entry = find_vector_override(name); entry != nullptr) {
        if (entry->enabled) {
            return ResolvedValue{true, entry->value, name_};
        }
    }
    if (parent_ != nullptr) {
        return parent_->resolve_vector(name);
    }
    const MaterialParameter* parameter = root_->parameter(name);
    if (parameter == nullptr ||
        (parameter->type != ValueType::Vector2 && parameter->type != ValueType::Vector3 &&
         parameter->type != ValueType::Vector4)) {
        return ResolvedValue{};
    }
    return ResolvedValue{true, parameter->default_value, root_->name()};
}

ResolvedTexture MaterialInstance::resolve_texture(std::string_view name) const {
    if (const TextureOverride* entry = find_texture_override(name); entry != nullptr) {
        if (entry->enabled) {
            return ResolvedTexture{true, entry->texture, name_};
        }
    }
    if (parent_ != nullptr) {
        return parent_->resolve_texture(name);
    }
    const MaterialParameter* parameter = root_->parameter(name);
    if (parameter == nullptr || parameter->type != ValueType::Texture) {
        return ResolvedTexture{};
    }
    return ResolvedTexture{true, 0, root_->name()};
}

void MaterialInstance::resolve_all(MaterialParameterValues& values) const {
    for (const MaterialParameter& parameter : root_->parameters()) {
        if (parameter.type == ValueType::Scalar) {
            const ResolvedValue resolved = resolve_scalar(parameter.name);
            if (resolved.found) {
                values.scalars[parameter.name] = Vec4{resolved.value.x, 0.0f, 0.0f, 0.0f};
            }
        } else if (parameter.type == ValueType::Vector2 || parameter.type == ValueType::Vector3 ||
                   parameter.type == ValueType::Vector4) {
            const ResolvedValue resolved = resolve_vector(parameter.name);
            if (resolved.found) {
                values.vectors[parameter.name] = resolved.value;
            }
        }
    }
}

const StaticSwitchValueOverride* MaterialInstance::find_static_switch(std::string_view name) const {
    const auto found = std::find_if(switches_.begin(), switches_.end(),
                                    [name](const StaticSwitchValueOverride& entry) {
                                        return entry.name == name;
                                    });
    return found == switches_.end() ? nullptr : &*found;
}

bool MaterialInstance::set_static_switch(std::string_view name, bool value) {
    if (!declares_switch(name)) {
        return false;
    }
    for (StaticSwitchValueOverride& entry : switches_) {
        if (entry.name == name) {
            entry.value = value;
            return true;
        }
    }
    switches_.push_back(StaticSwitchValueOverride{std::string(name), value});
    return true;
}

bool MaterialInstance::remove_static_switch(std::string_view name) {
    const auto before = switches_.size();
    std::erase_if(switches_, [name](const StaticSwitchValueOverride& entry) {
        return entry.name == name;
    });
    return switches_.size() != before;
}

bool MaterialInstance::static_switch_value(std::string_view name) const {
    if (const StaticSwitchValueOverride* entry = find_static_switch(name); entry != nullptr) {
        return entry->value;
    }
    if (parent_ != nullptr) {
        return parent_->static_switch_value(name);
    }
    const StaticSwitch* authored = root_->switch_manifest().find(name);
    return authored != nullptr && authored->default_value;
}

void MaterialInstance::gather_static_switch_overrides(
    std::unordered_map<std::string, bool>& values) const {
    if (parent_ != nullptr) {
        parent_->gather_static_switch_overrides(values);
    }
    for (const StaticSwitchValueOverride& entry : switches_) {
        values[entry.name] = entry.value;
    }
}

u64 MaterialInstance::static_switch_key() const {
    std::unordered_map<std::string, bool> values;
    gather_static_switch_overrides(values);
    return root_->switch_manifest().key(values);
}

MaterialPermutationKey MaterialInstance::permutation() const {
    std::unordered_map<std::string, bool> values;
    gather_static_switch_overrides(values);
    return make_permutation_key(root_->switch_manifest(), values, root_->feature_flags());
}

} // namespace whale::material
