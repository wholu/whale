#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "whale/core/Config.h"
#include "whale/material/MaterialDiagnostics.h"
#include "whale/material/MaterialGraph.h"

namespace whale::material {

// One bit per named static switch, assigned by sorted name so a graph edit that reorders nodes
// cannot renumber the key. The manifest generation changes whenever the set of names or their
// authored defaults changes.
inline constexpr u32 kMaxStaticSwitches = 64;
inline constexpr u32 kMaxFeatureBits = 32;

struct StaticSwitch {
    std::string name;
    bool default_value = false;
    u8 bit = 0;
};

class SwitchManifest {
public:
    SwitchManifest() = default;

    // Collects every named StaticSwitch node, unifies identical declarations, and assigns bits in
    // name order. Conflicts and more than 64 switches are reported through diagnostics.
    [[nodiscard]] static SwitchManifest from_graph(const MaterialGraph& graph,
                                                   std::vector<MaterialDiagnostic>* diagnostics);

    [[nodiscard]] const std::vector<StaticSwitch>& switches() const { return switches_; }
    [[nodiscard]] bool empty() const { return switches_.empty(); }
    [[nodiscard]] const StaticSwitch* find(std::string_view name) const;
    [[nodiscard]] int bit_for(std::string_view name) const;

    // Key for an override map: absent switches contribute their authored default.
    [[nodiscard]] u64 key(const std::unordered_map<std::string, bool>& overrides) const;
    [[nodiscard]] bool value(std::string_view name,
                             const std::unordered_map<std::string, bool>& overrides,
                             bool& out) const;

    // Hash of names, bits, and defaults. A changed manifest invalidates compiled permutations.
    [[nodiscard]] u32 generation() const;
    [[nodiscard]] u64 hash() const;

private:
    std::vector<StaticSwitch> switches_;
};

// Feature bits shared with the fixed uber-shader so the graph path can select the same PSOs.
// Values mirror engine/renderer/include/whale/renderer/Material.h exactly.
enum UberMaterialFlag : u32 {
    UberFlagAlphaMask = 1u << 0,
    UberFlagDoubleSided = 1u << 1,
    UberFlagNormalMap = 1u << 2,
    UberFlagEmissive = 1u << 3,
    UberFlagOcclusion = 1u << 4,
    UberFlagNoShadow = 1u << 5,
    UberFlagToon = 1u << 6,
    UberFlagHair = 1u << 7,
    UberFlagSkin = 1u << 8,
    UberFlagLayeredCoverageMask = 1u << 9,
    UberFlagEye = 1u << 10,
    UberFlagUnlit = 1u << 11,
    UberFlagToonPbrSpecular = 1u << 12,
    UberFlagClearcoat = 1u << 13,
    UberFlagSheen = 1u << 14,
    UberFlagAnisotropy = 1u << 15,
    UberFlagTransmission = 1u << 16,
};

enum UberPermutationBit : u32 {
    UberPermutationAlphaMask = 1u << 0,
    UberPermutationNormalMap = 1u << 1,
    UberPermutationDoubleSided = 1u << 2,
    UberPermutationToon = 1u << 3,
    UberPermutationSkinned = 1u << 4,
    UberPermutationClearcoat = 1u << 5,
    UberPermutationSheen = 1u << 6,
    UberPermutationAnisotropy = 1u << 7,
    UberPermutationTransmission = 1u << 8,
};

// Fragment permutation bits for a material flag word. Single source of truth used by
// renderer::shader_permutation, so the graph compiler and the fixed uber-shader cannot drift.
[[nodiscard]] u32 uber_shader_permutation(u32 material_flags);

struct MaterialPermutationKey {
    u64 switch_bits = 0;
    u32 feature_bits = 0;
    u32 manifest_generation = 0;

    // Hash used as a map key. The components stay available so callers can serialize or compare
    // the switch/feature halves independently.
    u64 value = 0;

    [[nodiscard]] bool valid() const { return value != 0; }
};

[[nodiscard]] MaterialPermutationKey make_permutation_key(
    const SwitchManifest& manifest, const std::unordered_map<std::string, bool>& overrides,
    u32 material_feature_flags);

} // namespace whale::material
