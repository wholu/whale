#include "whale/material/MaterialPermutation.h"

#include <algorithm>
#include <map>

#include "whale/material/MaterialHash.h"

namespace whale::material {

SwitchManifest SwitchManifest::from_graph(const MaterialGraph& graph,
                                          std::vector<MaterialDiagnostic>* diagnostics) {
    SwitchManifest manifest;
    std::map<std::string, StaticSwitch> by_name;

    for (const Node& node : graph.nodes()) {
        if (node.kind != NodeKind::StaticSwitch) {
            continue;
        }
        if (node.name.empty()) {
            if (diagnostics != nullptr) {
                diagnostics->push_back(MaterialDiagnostic{DiagnosticSeverity::Error,
                                                          DiagnosticCode::InvalidParameterName, node.id,
                                                          kInvalidPin,
                                                          "static switch has an empty name"});
            }
            continue;
        }
        const auto existing = by_name.find(node.name);
        if (existing == by_name.end()) {
            by_name.emplace(node.name, StaticSwitch{node.name, node.boolean, 0});
        } else if (existing->second.default_value != node.boolean) {
            if (diagnostics != nullptr) {
                diagnostics->push_back(MaterialDiagnostic{
                    DiagnosticSeverity::Error, DiagnosticCode::StaticSwitchConflict, node.id,
                    kInvalidPin,
                    "static switch '" + node.name + "' is declared with conflicting defaults"});
            }
        }
    }

    if (by_name.size() > kMaxStaticSwitches) {
        if (diagnostics != nullptr) {
            diagnostics->push_back(MaterialDiagnostic{
                DiagnosticSeverity::Error, DiagnosticCode::StaticSwitchOverflow, kInvalidNode,
                kInvalidPin,
                "graph declares " + std::to_string(by_name.size()) + " static switches; the key holds " +
                    std::to_string(kMaxStaticSwitches)});
        }
        by_name.clear();
    }

    u8 bit = 0;
    for (auto& [name, entry] : by_name) {
        entry.bit = bit++;
        manifest.switches_.push_back(entry);
    }
    return manifest;
}

const StaticSwitch* SwitchManifest::find(std::string_view name) const {
    const auto found = std::find_if(switches_.begin(), switches_.end(), [name](const StaticSwitch& entry) {
        return entry.name == name;
    });
    return found == switches_.end() ? nullptr : &*found;
}

int SwitchManifest::bit_for(std::string_view name) const {
    const StaticSwitch* entry = find(name);
    return entry == nullptr ? -1 : static_cast<int>(entry->bit);
}

u64 SwitchManifest::key(const std::unordered_map<std::string, bool>& overrides) const {
    u64 bits = 0;
    for (const StaticSwitch& entry : switches_) {
        const auto found = overrides.find(entry.name);
        const bool value = found == overrides.end() ? entry.default_value : found->second;
        if (value) {
            bits |= (1ull << entry.bit);
        }
    }
    return bits;
}

bool SwitchManifest::value(std::string_view name,
                           const std::unordered_map<std::string, bool>& overrides, bool& out) const {
    const StaticSwitch* entry = find(name);
    if (entry == nullptr) {
        return false;
    }
    const auto found = overrides.find(std::string(name));
    out = found == overrides.end() ? entry->default_value : found->second;
    return true;
}

u64 SwitchManifest::hash() const {
    u64 hash = hash_string(kMaterialHashOffset, "whale.material.switch_manifest.v1");
    hash = hash_u64(hash, switches_.size());
    for (const StaticSwitch& entry : switches_) {
        hash = hash_string(hash, entry.name);
        hash = hash_bool(hash, entry.default_value);
        hash = hash_u32(hash, entry.bit);
    }
    return hash;
}

u32 SwitchManifest::generation() const {
    const u64 value = hash();
    // 32 bits is plenty for invalidation; avoid zero so an empty manifest still has a generation.
    return static_cast<u32>(value ^ (value >> 32)) | 1u;
}

u32 uber_shader_permutation(u32 material_flags) {
    u32 key = 0;
    if ((material_flags & UberFlagAlphaMask) != 0) {
        key |= UberPermutationAlphaMask;
    }
    if ((material_flags & UberFlagNormalMap) != 0) {
        key |= UberPermutationNormalMap;
    }
    if ((material_flags & UberFlagDoubleSided) != 0) {
        key |= UberPermutationDoubleSided;
    }
    if ((material_flags & (UberFlagToon | UberFlagHair | UberFlagSkin)) != 0) {
        key |= UberPermutationToon;
    }
    if ((material_flags & UberFlagClearcoat) != 0) {
        key |= UberPermutationClearcoat;
    }
    if ((material_flags & UberFlagSheen) != 0) {
        key |= UberPermutationSheen;
    }
    if ((material_flags & UberFlagAnisotropy) != 0) {
        key |= UberPermutationAnisotropy;
    }
    if ((material_flags & UberFlagTransmission) != 0) {
        key |= UberPermutationTransmission;
    }
    return key;
}

MaterialPermutationKey make_permutation_key(const SwitchManifest& manifest,
                                            const std::unordered_map<std::string, bool>& overrides,
                                            u32 material_feature_flags) {
    MaterialPermutationKey key;
    key.switch_bits = manifest.key(overrides);
    key.feature_bits = uber_shader_permutation(material_feature_flags);
    key.manifest_generation = manifest.generation();
    u64 hash = hash_string(kMaterialHashOffset, "whale.material.permutation.v1");
    hash = hash_u64(hash, key.switch_bits);
    hash = hash_u32(hash, key.feature_bits);
    hash = hash_u32(hash, key.manifest_generation);
    key.value = hash;
    return key;
}

} // namespace whale::material
