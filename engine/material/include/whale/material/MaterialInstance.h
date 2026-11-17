#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/material/MaterialCompiler.h"
#include "whale/material/MaterialDiagnostics.h"
#include "whale/material/MaterialEval.h"
#include "whale/material/MaterialGraph.h"
#include "whale/material/MaterialPermutation.h"

namespace whale::material {

class MaterialCache;

inline constexpr u32 kMaxMaterialInstanceDepth = 8;

struct ScalarOverride {
    std::string name;
    f32 value = 0.0f;
    bool enabled = true;
};

struct VectorOverride {
    std::string name;
    Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
    bool enabled = true;
};

struct TextureOverride {
    std::string name;
    // Opaque binding id (asset handle); zero means explicitly unbound.
    u64 texture = 0;
    bool enabled = true;
};

struct StaticSwitchValueOverride {
    std::string name;
    bool value = false;
};

struct ResolvedValue {
    bool found = false;
    Vec4 value{0.0f, 0.0f, 0.0f, 0.0f};
    // Name of the instance that supplied the value (the root material's name for authored
    // defaults), so a UI can show where an inherited value comes from.
    std::string source;
};

struct ResolvedTexture {
    bool found = false;
    u64 texture = 0;
    std::string source;
};

// The authored material: graph, parameter defaults, static-switch manifest, and the last good
// compile. A failed compile marks the definition stale but never discards the last good plan.
class MaterialDefinition {
public:
    explicit MaterialDefinition(std::string name, MaterialGraph graph = {});

    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] const MaterialGraph& graph() const { return graph_; }
    [[nodiscard]] MaterialGraph& graph() { return graph_; }

    // Sorted authored parameters with the same order the compiler uses. Computed on demand from
    // the graph, so instances resolve defaults without requiring a successful compile.
    [[nodiscard]] const std::vector<MaterialParameter>& parameters() const { return authored_; }
    [[nodiscard]] const MaterialParameter* parameter(std::string_view name) const;
    void refresh_parameters();
    void refresh_switch_manifest();

    // Applies a compile result: success replaces the last good plan and clears staleness; failure
    // records diagnostics, keeps the previous plan, and marks the material stale.
    bool apply_compile_result(MaterialCompileResult&& result);
    bool compile(MaterialCache& cache, const MaterialCompileOptions& options = {});

    [[nodiscard]] const MaterialPlan* plan() const { return last_good_.get(); }
    [[nodiscard]] bool has_compiled() const { return last_good_ != nullptr; }
    [[nodiscard]] bool stale() const { return stale_; }
    [[nodiscard]] const std::vector<MaterialDiagnostic>& diagnostics() const { return diagnostics_; }
    [[nodiscard]] const SwitchManifest& switch_manifest() const { return switches_; }
    [[nodiscard]] u64 source_hash() const;
    [[nodiscard]] u64 artifact_key() const;
    [[nodiscard]] u32 feature_flags() const { return feature_flags_; }
    void set_feature_flags(u32 flags) { feature_flags_ = flags; }

private:
    std::string name_;
    MaterialGraph graph_;
    SwitchManifest switches_;
    std::vector<MaterialParameter> authored_;
    std::unique_ptr<MaterialPlan> last_good_;
    std::vector<MaterialDiagnostic> diagnostics_;
    bool stale_ = false;
    u32 feature_flags_ = 0;
};

// Parameter overrides plus static switches on top of a material or another instance. Overrides
// walk the parent chain nearest-first; a disabled override keeps its stored value but inherits.
class MaterialInstance {
public:
    explicit MaterialInstance(std::string name, MaterialDefinition& root);
    explicit MaterialInstance(std::string name, MaterialInstance& parent);
    ~MaterialInstance() = default;

    MaterialInstance(const MaterialInstance&) = delete;
    MaterialInstance& operator=(const MaterialInstance&) = delete;
    MaterialInstance(MaterialInstance&&) = delete;
    MaterialInstance& operator=(MaterialInstance&&) = delete;

    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] MaterialDefinition& root() const { return *root_; }
    [[nodiscard]] MaterialInstance* parent() const { return parent_; }
    [[nodiscard]] u32 depth() const;

    // Rejects a parent that would form a cycle or exceed kMaxMaterialInstanceDepth.
    bool set_parent(MaterialInstance& parent);

    bool set_scalar(std::string_view parameter_name, f32 value);
    bool set_vector(std::string_view parameter_name, const Vec4& value);
    bool set_texture(std::string_view parameter_name, u64 texture);
    bool set_override_enabled(std::string_view parameter_name, bool enabled);
    bool remove_override(std::string_view parameter_name);

    [[nodiscard]] const ScalarOverride* find_scalar_override(std::string_view name) const;
    [[nodiscard]] const VectorOverride* find_vector_override(std::string_view name) const;
    [[nodiscard]] const TextureOverride* find_texture_override(std::string_view name) const;

    [[nodiscard]] ResolvedValue resolve_scalar(std::string_view name) const;
    [[nodiscard]] ResolvedValue resolve_vector(std::string_view name) const;
    [[nodiscard]] ResolvedTexture resolve_texture(std::string_view name) const;

    // Flattens every parameter into the evaluator's value maps. Texture bindings are not included.
    void resolve_all(MaterialParameterValues& values) const;

    bool set_static_switch(std::string_view name, bool value);
    bool remove_static_switch(std::string_view name);
    [[nodiscard]] const StaticSwitchValueOverride* find_static_switch(std::string_view name) const;
    [[nodiscard]] bool static_switch_value(std::string_view name) const;
    void gather_static_switch_overrides(std::unordered_map<std::string, bool>& values) const;

    [[nodiscard]] MaterialPermutationKey permutation() const;
    [[nodiscard]] u64 static_switch_key() const;

    [[nodiscard]] const std::vector<ScalarOverride>& scalar_overrides() const { return scalars_; }
    [[nodiscard]] const std::vector<VectorOverride>& vector_overrides() const { return vectors_; }
    [[nodiscard]] const std::vector<TextureOverride>& texture_overrides() const { return textures_; }
    [[nodiscard]] const std::vector<StaticSwitchValueOverride>& static_switch_overrides() const {
        return switches_;
    }

private:
    [[nodiscard]] bool declares_scalar(std::string_view name) const;
    [[nodiscard]] bool declares_vector(std::string_view name) const;
    [[nodiscard]] bool declares_texture(std::string_view name) const;
    [[nodiscard]] bool declares_switch(std::string_view name) const;

    std::string name_;
    MaterialDefinition* root_ = nullptr;
    MaterialInstance* parent_ = nullptr;
    std::vector<ScalarOverride> scalars_;
    std::vector<VectorOverride> vectors_;
    std::vector<TextureOverride> textures_;
    std::vector<StaticSwitchValueOverride> switches_;
};

} // namespace whale::material
