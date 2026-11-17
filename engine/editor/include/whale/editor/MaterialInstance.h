#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/FormatMagic.h"
#include "whale/editor/MaterialCompile.h"
#include "whale/editor/MaterialGraph.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// `.matinst` stores only what diverges from the parent (Lumina's
// SMaterialParameterOverride): a scalar/vector/texture value or a static-switch flip.
// Absence is the inherit state, so a disabled override keeps its stored value for later.
struct MaterialScalarOverride {
    std::string name;
    bool enabled = true;
    f32 value = 0.0f;
};

struct MaterialVectorOverride {
    std::string name;
    bool enabled = true;
    Vec4 value{};
};

struct MaterialTextureOverride {
    std::string name;
    bool enabled = true;
    std::string texture;
};

struct MaterialSwitchOverride {
    std::string name;
    bool enabled = true;
    bool value = false;
};

class MaterialInstance {
public:
    static constexpr u16 kFormatVersion = 1;
    static constexpr std::string_view kMagic = format::kMaterialInstance;
    static constexpr u32 kMaxChainDepth = 8;

    std::string name = "Material Instance";
    asset::AssetId parent;

    // Opt-in final scope: this instance's stored overrides are the effective
    // static state for everything below it. Descendant overrides are ignored by effective
    // reads but kept in storage, so clearing this flag restores them. Default false keeps
    // existing instances and v1 files byte-identical.
    bool is_final = false;

    [[nodiscard]] bool set_scalar(std::string name, f32 value);
    [[nodiscard]] bool set_vector(std::string name, Vec4 value);
    [[nodiscard]] bool set_texture(std::string name, std::string texture);
    [[nodiscard]] bool set_switch(std::string name, bool value);
    [[nodiscard]] bool set_enabled(std::string_view name, bool enabled);
    [[nodiscard]] bool clear(std::string_view name);

    [[nodiscard]] const MaterialScalarOverride* find_scalar(std::string_view name) const;
    [[nodiscard]] const MaterialVectorOverride* find_vector(std::string_view name) const;
    [[nodiscard]] const MaterialTextureOverride* find_texture(std::string_view name) const;
    [[nodiscard]] const MaterialSwitchOverride* find_switch(std::string_view name) const;

    [[nodiscard]] std::string serialize() const;
    [[nodiscard]] static bool parse(std::string_view text, MaterialInstance& instance,
                                    std::string* error = nullptr);
    [[nodiscard]] bool save(const std::filesystem::path& path,
                            std::string* error = nullptr) const;
    [[nodiscard]] bool load(const std::filesystem::path& path, std::string* error = nullptr);

private:
    std::vector<MaterialScalarOverride> scalars_;
    std::vector<MaterialVectorOverride> vectors_;
    std::vector<MaterialTextureOverride> textures_;
    std::vector<MaterialSwitchOverride> switches_;
};

// A value resolved through the parent chain. `source` names the level that supplied it,
// which the UI shows beside the field ("Roughness — from Toon Master").
struct MaterialResolvedValue {
    bool found = false;
    bool overridden = false;
    Vec4 value{};
    std::string texture;
    std::string source;
    asset::AssetId source_id;
};

// Owns base graphs and their instances. Resolution is linear in chain depth (max 8,
// matching Lumina), and a reparent that would cycle or exceed the limit is rejected.
class MaterialLibrary {
public:
    struct BaseMaterial {
        asset::AssetId id;
        std::string name;
        MaterialGraph graph;
    };
    struct InstanceEntry {
        asset::AssetId id;
        MaterialInstance instance;
    };

    [[nodiscard]] asset::AssetId add_base(std::string name, MaterialGraph graph);
    [[nodiscard]] bool remove_base(asset::AssetId id);
    [[nodiscard]] asset::AssetId add_instance(std::string name, asset::AssetId parent,
                                              std::string* error = nullptr);
    [[nodiscard]] bool reparent_instance(asset::AssetId instance, asset::AssetId parent,
                                         std::string* error = nullptr);
    [[nodiscard]] bool remove_instance(asset::AssetId instance);

    [[nodiscard]] const BaseMaterial* find_base(asset::AssetId id) const;
    [[nodiscard]] BaseMaterial* find_base(asset::AssetId id);
    [[nodiscard]] const InstanceEntry* find_instance(asset::AssetId id) const;
    [[nodiscard]] InstanceEntry* find_instance(asset::AssetId id);
    [[nodiscard]] const MaterialGraph* find_graph(asset::AssetId material) const;
    [[nodiscard]] const std::vector<BaseMaterial>& bases() const { return bases_; }
    [[nodiscard]] const std::vector<InstanceEntry>& instances() const { return instances_; }

    [[nodiscard]] std::vector<std::string> chain_names(asset::AssetId material) const;

    [[nodiscard]] MaterialResolvedValue resolve_scalar(asset::AssetId material,
                                                       std::string_view name) const;
    [[nodiscard]] MaterialResolvedValue resolve_vector(asset::AssetId material,
                                                       std::string_view name) const;
    [[nodiscard]] MaterialResolvedValue resolve_texture(asset::AssetId material,
                                                        std::string_view name) const;
    [[nodiscard]] MaterialResolvedValue resolve_switch(asset::AssetId material,
                                                       std::string_view name) const;

    // Root graph plus every resolved switch override, ready for the compiler boundary.
    [[nodiscard]] MaterialCompileJob make_compile_job(
        asset::AssetId material, u32 generation,
        std::span<const MaterialCollectionHash> collections = {}) const;

private:
    [[nodiscard]] bool validate_parent(asset::AssetId instance, asset::AssetId parent,
                                       std::string* error) const;

    std::vector<BaseMaterial> bases_;
    std::vector<InstanceEntry> instances_;
    u32 instance_serial_ = 1;
};

// Opt-in diagnostics (off by default, no effect on resolution): each effective-chain
// rebuild from stored parent ids increments the counter. Lets tests verify that toggling
// final scope re-derives the chain without loading or rebuilding descendants.
void set_material_chain_probe(bool enabled);
void reset_material_chain_recompute_count();
[[nodiscard]] u64 material_chain_recompute_count();

// Named, versioned global uniform block. Editing any entry bumps `version` and rehashes,
// so every dependent material's source hash changes and its artifact is invalidated.
struct MaterialCollectionEntry {
    std::string name;
    MaterialParameterType type = MaterialParameterType::Scalar;
    Vec4 value{};
};

class MaterialCollection {
public:
    std::string name;
    u32 version = 1;
    asset::Hash128 hash;
    std::vector<MaterialCollectionEntry> entries;

    [[nodiscard]] bool set_scalar(std::string name, f32 value);
    [[nodiscard]] bool set_vector(std::string name, Vec4 value);
    [[nodiscard]] const MaterialCollectionEntry* find(std::string_view name) const;
    void recompute_hash();
};

class MaterialCollectionLibrary {
public:
    [[nodiscard]] MaterialCollection* upsert(std::string name);
    [[nodiscard]] const MaterialCollection* find(std::string_view name) const;
    [[nodiscard]] MaterialCollection* find(std::string_view name);
    [[nodiscard]] std::vector<MaterialCollection>& collections() { return collections_; }
    [[nodiscard]] const std::vector<MaterialCollection>& collections() const {
        return collections_;
    }

    // Hashes of every collection the graph references through CollectionScalar /
    // CollectionVector nodes, ordered by name for a stable source hash.
    [[nodiscard]] std::vector<MaterialCollectionHash> hashes_for(const MaterialGraph& graph) const;
    // Names of graphs that would be invalidated by editing `collection`.
    [[nodiscard]] std::vector<std::string> dependents(
        std::span<const MaterialGraph* const> graphs, std::string_view collection) const;

private:
    std::vector<MaterialCollection> collections_;
};

} // namespace whale::editor
