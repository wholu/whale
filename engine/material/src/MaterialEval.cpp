#include "whale/material/MaterialEval.h"

#include <algorithm>
#include <cmath>

namespace whale::material {
namespace {

[[nodiscard]] f32 component(const Vec4& value, u32 index) {
    switch (index) {
    case 0: return value.x;
    case 1: return value.y;
    case 2: return value.z;
    default: return value.w;
    }
}

void set_component(Vec4& value, u32 index, f32 channel) {
    switch (index) {
    case 0: value.x = channel; break;
    case 1: value.y = channel; break;
    case 2: value.z = channel; break;
    default: value.w = channel; break;
    }
}

[[nodiscard]] Vec4 make_components(ValueType type, const f32 values[4]) {
    Vec4 result{0.0f, 0.0f, 0.0f, 0.0f};
    const u32 count = component_count(type);
    for (u32 index = 0; index < count; ++index) {
        set_component(result, index, values[index]);
    }
    return result;
}

// Must stay identical to the compiler's conversion: scalar splats, widened vectors zero-fill,
// narrowed vectors truncate.
[[nodiscard]] Vec4 convert_value(const Vec4& value, ValueType from, ValueType to) {
    if (from == to) {
        return value;
    }
    if (!is_numeric(from) || !is_numeric(to)) {
        return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    }
    const u32 from_count = component_count(from);
    const u32 to_count = component_count(to);
    f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (u32 index = 0; index < to_count; ++index) {
        if (from_count == 1) {
            out[index] = value.x;
        } else if (index < from_count) {
            out[index] = component(value, index);
        }
    }
    return make_components(to, out);
}

[[nodiscard]] Vec3 vec3_of(const Vec4& value) {
    return Vec3{value.x, value.y, value.z};
}

[[nodiscard]] Vec4 vec4_of(const Vec3& value, f32 w = 0.0f) {
    return Vec4{value.x, value.y, value.z, w};
}

[[nodiscard]] Vec3 normalize3(const Vec3& value) {
    const f32 length_squared = value.x * value.x + value.y * value.y + value.z * value.z;
    if (length_squared <= 0.0f) {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    const f32 inverse = 1.0f / std::sqrt(length_squared);
    return Vec3{value.x * inverse, value.y * inverse, value.z * inverse};
}

[[nodiscard]] ValueType numeric_type_for_count(u32 count) {
    switch (count) {
    case 1: return ValueType::Scalar;
    case 2: return ValueType::Vector2;
    case 3: return ValueType::Vector3;
    default: return ValueType::Vector4;
    }
}

[[nodiscard]] Vec4 normalize4(const Vec4& value, u32 count) {
    f32 length_squared = 0.0f;
    for (u32 index = 0; index < count; ++index) {
        length_squared += component(value, index) * component(value, index);
    }
    if (length_squared <= 0.0f) {
        return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 inverse = 1.0f / std::sqrt(length_squared);
    f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (u32 index = 0; index < count; ++index) {
        out[index] = component(value, index) * inverse;
    }
    return make_components(numeric_type_for_count(count), out);
}

[[nodiscard]] Vec4 mask_value(const Vec4& source, ValueType from, ComponentMask mask) {
    static constexpr u32 kChannels[8][4] = {
        {0, 1, 2, 3}, {0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3},
        {0, 1, 0, 0}, {1, 2, 0, 0}, {0, 1, 2, 0},
    };
    const u32 count = mask_component_count(mask);
    const u32 from_count = component_count(from);
    f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (u32 index = 0; index < count; ++index) {
        const u32 channel = kChannels[static_cast<u32>(mask)][index];
        if (from_count == 1) {
            out[index] = source.x;
        } else if (channel < from_count) {
            out[index] = component(source, channel);
        }
    }
    return make_components(mask_value_type(mask), out);
}

class Evaluator {
public:
    Evaluator(const MaterialPlan& plan, const MaterialSampleInputs& inputs, const TextureSampler& sampler,
              const MaterialParameterValues& values)
        : plan_(plan), inputs_(inputs), sampler_(sampler), values_(values) {
        results_.resize(plan.instructions.size(), Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    }

    [[nodiscard]] MaterialSurfaceValue run() {
        for (usize index = 0; index < plan_.instructions.size(); ++index) {
            results_[index] = evaluate_instruction(static_cast<u32>(index));
        }

        MaterialSurfaceValue surface;
        surface.base_color = plan_.outputs.base_color == kInvalidInstruction
                                 ? Vec3{1.0f, 1.0f, 1.0f}
                                 : vec3_of(convert_value(output(plan_.outputs.base_color),
                                                         type_of(plan_.outputs.base_color),
                                                         ValueType::Vector3));
        surface.metallic = plan_.outputs.metallic == kInvalidInstruction
                               ? 0.0f
                               : convert_value(output(plan_.outputs.metallic),
                                               type_of(plan_.outputs.metallic), ValueType::Scalar)
                                     .x;
        surface.roughness = plan_.outputs.roughness == kInvalidInstruction
                                ? 1.0f
                                : convert_value(output(plan_.outputs.roughness),
                                                type_of(plan_.outputs.roughness), ValueType::Scalar)
                                      .x;
        if (plan_.outputs.normal == kInvalidInstruction) {
            surface.normal = normalize3(inputs_.normal);
        } else {
            surface.normal = vec3_of(convert_value(output(plan_.outputs.normal),
                                                   type_of(plan_.outputs.normal), ValueType::Vector3));
        }
        surface.emissive = plan_.outputs.emissive == kInvalidInstruction
                               ? Vec3{0.0f, 0.0f, 0.0f}
                               : vec3_of(convert_value(output(plan_.outputs.emissive),
                                                       type_of(plan_.outputs.emissive),
                                                       ValueType::Vector3));
        surface.opacity = plan_.outputs.opacity == kInvalidInstruction
                              ? 1.0f
                              : convert_value(output(plan_.outputs.opacity),
                                              type_of(plan_.outputs.opacity), ValueType::Scalar)
                                    .x;
        surface.ambient_occlusion =
            plan_.outputs.ambient_occlusion == kInvalidInstruction
                ? 1.0f
                : convert_value(output(plan_.outputs.ambient_occlusion),
                                type_of(plan_.outputs.ambient_occlusion), ValueType::Scalar)
                      .x;
        surface.world_position_offset =
            plan_.outputs.world_position_offset == kInvalidInstruction
                ? Vec3{0.0f, 0.0f, 0.0f}
                : vec3_of(convert_value(output(plan_.outputs.world_position_offset),
                                        type_of(plan_.outputs.world_position_offset),
                                        ValueType::Vector3));
        return surface;
    }

private:
    [[nodiscard]] Vec4 output(u32 index) const {
        if (index == kInvalidInstruction) {
            return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
        }
        return results_[index];
    }

    [[nodiscard]] ValueType type_of(u32 index) const {
        return index == kInvalidInstruction ? ValueType::Scalar : plan_.instructions[index].type;
    }

    [[nodiscard]] Vec4 parameter_scalar(std::string_view name) const {
        const auto found = values_.scalars.find(std::string(name));
        if (found != values_.scalars.end()) {
            return found->second;
        }
        const MaterialParameter* parameter = find_layout(name);
        return parameter == nullptr ? Vec4{0.0f, 0.0f, 0.0f, 0.0f} : parameter->default_value;
    }

    [[nodiscard]] Vec4 parameter_vector(std::string_view name) const {
        const auto found = values_.vectors.find(std::string(name));
        if (found != values_.vectors.end()) {
            return found->second;
        }
        const MaterialParameter* parameter = find_layout(name);
        return parameter == nullptr ? Vec4{0.0f, 0.0f, 0.0f, 0.0f} : parameter->default_value;
    }

    [[nodiscard]] const MaterialParameter* find_layout(std::string_view name) const {
        for (const auto* list : {&plan_.layout.scalars, &plan_.layout.vectors, &plan_.layout.textures}) {
            const auto found = std::find_if(list->begin(), list->end(),
                                            [name](const MaterialParameter& parameter) {
                                                return parameter.name == name;
                                            });
            if (found != list->end()) {
                return &*found;
            }
        }
        return nullptr;
    }

    [[nodiscard]] Vec4 collection_value(const MaterialInstruction& instruction) const {
        const auto found = values_.collections.find(instruction.collection_id);
        if (found == values_.collections.end()) {
            return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
        }
        const bool scalar = instruction.kind == NodeKind::CollectionScalarParameter;
        const auto& map = scalar ? found->second.scalars : found->second.vectors;
        const auto entry = map.find(instruction.parameter);
        return entry == map.end() ? Vec4{0.0f, 0.0f, 0.0f, 0.0f} : entry->second;
    }

    [[nodiscard]] Vec4 evaluate_instruction(u32 index) {
        const MaterialInstruction& instruction = plan_.instructions[index];
        if (instruction.type == ValueType::Texture) {
            return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
        }
        if (instruction.folded) {
            return convert_value(instruction.constant, instruction.type, instruction.type);
        }

        const auto input = [this, &instruction](u32 input_index) {
            return results_[instruction.inputs[input_index]];
        };
        const auto input_type = [this, &instruction](u32 input_index) {
            return plan_.instructions[instruction.inputs[input_index]].type;
        };

        switch (instruction.kind) {
        case NodeKind::Constant:
            return instruction.constant;
        case NodeKind::ScalarParameter:
            return convert_value(parameter_scalar(instruction.parameter), ValueType::Scalar,
                                 instruction.type);
        case NodeKind::VectorParameter:
            return convert_value(parameter_vector(instruction.parameter), ValueType::Vector4,
                                 instruction.type);
        case NodeKind::TextureParameter:
            return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
        case NodeKind::CollectionScalarParameter:
            return convert_value(collection_value(instruction), ValueType::Scalar, instruction.type);
        case NodeKind::CollectionVectorParameter:
            return convert_value(collection_value(instruction), ValueType::Vector4, instruction.type);
        case NodeKind::UV: {
            const Vec4 transform = inputs_.uv_transform;
            return Vec4{inputs_.uv.x * transform.z + transform.x,
                        inputs_.uv.y * transform.w + transform.y, 0.0f, 0.0f};
        }
        case NodeKind::VertexColor:
            return inputs_.color;
        case NodeKind::WorldNormal:
            return vec4_of(normalize3(inputs_.normal));
        case NodeKind::WorldPosition:
            return vec4_of(inputs_.world_position);
        case NodeKind::TextureSample: {
            const Vec4 uv = convert_value(input(0), input_type(0), ValueType::Vector2);
            if (!sampler_) {
                return Vec4{1.0f, 1.0f, 1.0f, 1.0f};
            }
            return sampler_(instruction.parameter, Vec2{uv.x, uv.y});
        }
        case NodeKind::Add:
        case NodeKind::Subtract:
        case NodeKind::Multiply:
        case NodeKind::Divide:
        case NodeKind::Min:
        case NodeKind::Max:
        case NodeKind::Power: {
            const Vec4 first = convert_value(input(0), input_type(0), instruction.type);
            const Vec4 second = convert_value(input(1), input_type(1), instruction.type);
            const u32 count = component_count(instruction.type);
            f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (u32 c = 0; c < count; ++c) {
                const f32 a = component(first, c);
                const f32 b = component(second, c);
                switch (instruction.kind) {
                case NodeKind::Add: out[c] = a + b; break;
                case NodeKind::Subtract: out[c] = a - b; break;
                case NodeKind::Multiply: out[c] = a * b; break;
                case NodeKind::Divide: out[c] = b == 0.0f ? 0.0f : a / b; break;
                case NodeKind::Min: out[c] = std::min(a, b); break;
                case NodeKind::Max: out[c] = std::max(a, b); break;
                default: out[c] = std::pow(std::max(a, 0.0f), b); break;
                }
            }
            return make_components(instruction.type, out);
        }
        case NodeKind::Lerp: {
            const Vec4 a = convert_value(input(0), input_type(0), instruction.type);
            const Vec4 b = convert_value(input(1), input_type(1), instruction.type);
            const Vec4 t = convert_value(input(2), input_type(2), instruction.type);
            const u32 count = component_count(instruction.type);
            f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (u32 c = 0; c < count; ++c) {
                const f32 alpha = component(t, c);
                out[c] = component(a, c) * (1.0f - alpha) + component(b, c) * alpha;
            }
            return make_components(instruction.type, out);
        }
        case NodeKind::Clamp: {
            const Vec4 x = convert_value(input(0), input_type(0), instruction.type);
            const Vec4 low = convert_value(input(1), input_type(1), instruction.type);
            const Vec4 high = convert_value(input(2), input_type(2), instruction.type);
            const u32 count = component_count(instruction.type);
            f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (u32 c = 0; c < count; ++c) {
                out[c] = std::clamp(component(x, c), component(low, c), component(high, c));
            }
            return make_components(instruction.type, out);
        }
        case NodeKind::Saturate:
        case NodeKind::Abs:
        case NodeKind::OneMinus:
        case NodeKind::Frac:
        case NodeKind::Floor:
        case NodeKind::Sin:
        case NodeKind::Cos:
        case NodeKind::Sqrt:
        case NodeKind::Normalize: {
            const Vec4 x = convert_value(input(0), input_type(0), instruction.type);
            const u32 count = component_count(instruction.type);
            f32 out[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (u32 c = 0; c < count; ++c) {
                const f32 value = component(x, c);
                switch (instruction.kind) {
                case NodeKind::Saturate: out[c] = std::clamp(value, 0.0f, 1.0f); break;
                case NodeKind::Abs: out[c] = std::fabs(value); break;
                case NodeKind::OneMinus: out[c] = 1.0f - value; break;
                case NodeKind::Frac: out[c] = value - std::floor(value); break;
                case NodeKind::Floor: out[c] = std::floor(value); break;
                case NodeKind::Sin: out[c] = std::sin(value); break;
                case NodeKind::Cos: out[c] = std::cos(value); break;
                case NodeKind::Sqrt: out[c] = std::sqrt(std::max(value, 0.0f)); break;
                default: out[c] = value; break;
                }
            }
            if (instruction.kind == NodeKind::Normalize) {
                return normalize4(x, count);
            }
            return make_components(instruction.type, out);
        }
        case NodeKind::Dot: {
            const ValueType promoted = promote_numeric(input_type(0), input_type(1));
            const Vec4 a = convert_value(input(0), input_type(0), promoted);
            const Vec4 b = convert_value(input(1), input_type(1), promoted);
            f32 sum = 0.0f;
            for (u32 c = 0; c < component_count(promoted); ++c) {
                sum += component(a, c) * component(b, c);
            }
            return Vec4{sum, 0.0f, 0.0f, 0.0f};
        }
        case NodeKind::Cross: {
            const Vec3 a{input(0).x, input(0).y, input(0).z};
            const Vec3 b{input(1).x, input(1).y, input(1).z};
            return Vec4{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x, 0.0f};
        }
        case NodeKind::ComponentMask:
            return mask_value(input(0), input_type(0), instruction.mask);
        case NodeKind::StaticSwitch:
            return input(0);
        case NodeKind::Fresnel: {
            const Vec3 normal = normalize3(vec3_of(input(0)));
            const Vec3 view = normalize3(inputs_.view_dir);
            const f32 cosine = normal.x * view.x + normal.y * view.y + normal.z * view.z;
            return Vec4{std::pow(1.0f - std::clamp(cosine, 0.0f, 1.0f), instruction.scalar), 0.0f,
                        0.0f, 0.0f};
        }
        default:
            return Vec4{0.0f, 0.0f, 0.0f, 0.0f};
        }
    }

    const MaterialPlan& plan_;
    const MaterialSampleInputs& inputs_;
    const TextureSampler& sampler_;
    const MaterialParameterValues& values_;
    std::vector<Vec4> results_;
};

} // namespace

MaterialSurfaceValue evaluate_plan(const MaterialPlan& plan, const MaterialSampleInputs& inputs,
                                   const TextureSampler& sampler, const MaterialParameterValues& values) {
    Evaluator evaluator(plan, inputs, sampler, values);
    return evaluator.run();
}

MaterialSurfaceValue evaluate_material(const MaterialGraph& graph, const MaterialCompileOptions& options,
                                       const MaterialSampleInputs& inputs, const TextureSampler& sampler,
                                       const MaterialParameterValues& values) {
    const MaterialCompileResult result = compile_material(graph, options);
    if (!result.success) {
        return MaterialSurfaceValue{};
    }
    return evaluate_plan(result.plan, inputs, sampler, values);
}

} // namespace whale::material
