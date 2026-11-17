#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "whale/core/Config.h"
#include "whale/material/MaterialDiagnostics.h"
#include "whale/material/MaterialGraph.h"
#include "whale/material/MaterialParameterCollection.h"
#include "whale/material/MaterialPermutation.h"

namespace whale::material {

enum class MaterialTarget : u8 {
    Glsl,
    Hlsl,
};

enum class MaterialStage : u8 {
    Fragment,
    Vertex,
};

// Bumped whenever codegen, canonical hashing, or parameter packing changes, so stale artifacts are
// rejected by the cache.
inline constexpr u32 kMaterialCompilerVersion = 1;

// Generated UBO header: base_color, emissive, params, toon_skin_tint, uv_transform, alpha_cutoff.
// User scalars are packed four per vec4 after it; user vectors follow 16-byte aligned.
inline constexpr u32 kMaterialHeaderBytes = 96;
inline constexpr u32 kMaxMaterialScalars = 24;
inline constexpr u32 kMaxMaterialVectors = 24;
inline constexpr u32 kMaxMaterialTextures = 24;
inline constexpr u32 kMaxMaterialCollections = 2;
inline constexpr u32 kInvalidInstruction = 0xFFFFFFFFu;

struct MaterialCompileOptions {
    MaterialTarget target = MaterialTarget::Glsl;
    MaterialStage stage = MaterialStage::Fragment;
    // Values for named static switches. Absent switches use their authored default.
    std::unordered_map<std::string, bool> static_switch_overrides;
    // Collections bound by the material, as of this compile. Content hashes join the artifact key.
    std::vector<MaterialCollectionDesc> collections;
    // Uber-shader feature word (UberMaterialFlag) selected alongside this permutation.
    u32 feature_flags = 0;
    bool fold_constants = true;
    bool debug_comments = true;
    // Per-target cap on simultaneously bound parameter collections. Values below zero are clamped
    // to zero. A value other than the built-in default is mixed into the artifact key.
    // exposes this through a cvar
    // and per-platform ini; Whale has no equivalent, so this is a pure per-call options field.
    i32 max_collections = static_cast<i32>(kMaxMaterialCollections);
};

struct MaterialParameter {
    std::string name;
    ValueType type = ValueType::Scalar;
    u32 slot = 0;
    u32 offset = 0;
    // Texture bindings only: descriptor binding index (set 1, starting at 1).
    u32 binding = 0;
    Vec4 default_value{0.0f, 0.0f, 0.0f, 0.0f};
};

struct MaterialParameterLayout {
    std::vector<MaterialParameter> scalars;
    std::vector<MaterialParameter> vectors;
    std::vector<MaterialParameter> textures;
    u32 constant_buffer_bytes = kMaterialHeaderBytes;

    [[nodiscard]] const MaterialParameter* find(std::string_view name, ValueType type) const;
    [[nodiscard]] const MaterialParameter* find_any(std::string_view name) const;
    [[nodiscard]] u32 scalar_vec4_count() const {
        return static_cast<u32>((scalars.size() + 3u) / 4u);
    }
    // One vec4 is always declared, even with no scalar parameters, so the vector block offset is
    // fixed and matches generated source.
    [[nodiscard]] u32 scalar_vec4_storage() const {
        const u32 count = scalar_vec4_count();
        return count == 0 ? 1u : count;
    }
    [[nodiscard]] u32 vector_base() const {
        return kMaterialHeaderBytes + scalar_vec4_storage() * 16u;
    }
};

struct MaterialCollectionBinding {
    u64 id = 0;
    std::string name;
    // Sanitized identifier used in generated source.
    std::string identifier;
    // Set 2 binding index.
    u32 slot = 0;
    CollectionLayout layout;
    u64 content_hash = 0;
};

// One resolved SSA instruction. Inputs point at earlier instructions, never at graph nodes, so
// dead branches are gone and shared subgraphs are evaluated once. Constants are folded in place.
struct MaterialInstruction {
    NodeId node = kInvalidNode;
    NodeKind kind = NodeKind::Constant;
    ValueType type = ValueType::Invalid;
    bool folded = false;
    Vec4 constant{0.0f, 0.0f, 0.0f, 0.0f};

    u32 inputs[kMaxNodeInputs] = {kInvalidInstruction, kInvalidInstruction, kInvalidInstruction,
                                  kInvalidInstruction};

    // Parameter / static-switch / collection-parameter name.
    std::string parameter;
    u32 parameter_slot = 0;
    u32 texture_slot = 0;
    u32 texture_binding = 0;
    u64 collection_id = 0;
    u32 collection_slot = 0;
    // Index into MaterialPlan::collections.
    u32 collection_binding = kInvalidInstruction;

    ComponentMask mask = ComponentMask::RGBA;
    f32 scalar = 0.0f;
};

struct MaterialPlanOutputs {
    u32 base_color = kInvalidInstruction;
    u32 metallic = kInvalidInstruction;
    u32 roughness = kInvalidInstruction;
    u32 normal = kInvalidInstruction;
    u32 emissive = kInvalidInstruction;
    u32 opacity = kInvalidInstruction;
    u32 ambient_occlusion = kInvalidInstruction;
    u32 world_position_offset = kInvalidInstruction;

    [[nodiscard]] u32& at(MaterialProperty property);
    [[nodiscard]] u32 at(MaterialProperty property) const;
};

struct MaterialStats {
    u32 nodes = 0;
    u32 instructions = 0;
    u32 folded_instructions = 0;
    u32 texture_samples = 0;
    u32 math_operations = 0;
    u32 scalar_parameters = 0;
    u32 vector_parameters = 0;
    u32 texture_parameters = 0;
    u32 collection_bindings = 0;
    u32 source_bytes = 0;
};

struct MaterialPlan {
    std::vector<MaterialInstruction> instructions;
    MaterialPlanOutputs outputs;
    MaterialParameterLayout layout;
    SwitchManifest switches;
    std::vector<MaterialCollectionBinding> collections;
    MaterialPermutationKey permutation;
    MaterialTarget target = MaterialTarget::Glsl;
    MaterialStage stage = MaterialStage::Fragment;

    u64 graph_hash = 0;
    u64 source_hash = 0;
    u64 artifact_key = 0;

    std::string source;
    MaterialStats stats;

    [[nodiscard]] const MaterialInstruction* instruction(u32 index) const {
        return index < instructions.size() ? &instructions[index] : nullptr;
    }
};

struct MaterialCompileResult {
    bool success = false;
    MaterialPlan plan;
    std::vector<MaterialDiagnostic> diagnostics;
    u64 graph_hash = 0;
    u64 source_hash = 0;
    u64 artifact_key = 0;
    MaterialPermutationKey permutation;

    [[nodiscard]] bool has_errors() const { return whale::material::has_errors(diagnostics); }
    [[nodiscard]] std::string error_text() const;
};

// Compiles a graph into a resolved SSA plan plus GLSL/HLSL source. Pure: no global state and no
// I/O. Failures leave plan empty and populate diagnostics with node/pin focus.
[[nodiscard]] MaterialCompileResult compile_material(const MaterialGraph& graph,
                                                     const MaterialCompileOptions& options = {});

// The artifact cache key a successful compile would produce. Lets the cache look up an entry
// before emitting source; the key is part of MaterialCompileResult and must match.
[[nodiscard]] u64 material_artifact_key(const MaterialGraph& graph,
                                        const MaterialCompileOptions& options = {});

} // namespace whale::material
