#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/FormatMagic.h"

#include <array>
#include "whale/asset/CookedFormat.h"
#include "whale/asset/Hash.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

// WHLPATCH patch manifest.
//
// One manifest describes one patch layer on top of an exact previous build. A
// chain is the base pak followed by an ordered list of patch manifests; each
// manifest records the build id of the layer it applies to, the build id and
// digest of the patch pak it describes, and the hash of its parent manifest.
// Validating the chain therefore proves that a patch set is complete and
// applied in the intended order before anything is mounted.
//
// Header (64 bytes, little-endian):
//   0  magic[8]        "WHLPATCH"
//   8  major           u16, 1
//  10  minor           u16, 0
//  12  flags           u32, zero
//  16  payload_size    u64
//  24  payload_hash    Hash128 (hi then lo)
//  40  file_size       u64
//  48  reserved[16]    zero
//
// Payload:
//   u64 sequence
//   u64 base_build_id
//   u64 pak_build_id
//   Hash128 pak_digest
//   Hash128 parent_chain_hash
//   string package
//   string platform
//   u32 change_count
//   u32 removal_count
//   change[change_count]
//   removal[removal_count]
//
// Change record:
//   string path
//   u64 id_hi
//   u64 id_lo
//   u32 kind
//   u32 sub
//   u32 delta            0 = complete product, 1 = WHALED delta product
//   u32 reserved
//   u64 raw_size
//   Hash128 product_hash
//
// Removal record:
//   string path
//   u64 id_hi
//   u64 id_lo
//   u32 kind
//   u32 sub

inline constexpr std::array<u8, 8> kPatchManifestMagic = format::magic_bytes<8>(format::kPatchManifest);
inline constexpr u16 kPatchMajor = 1;
inline constexpr u16 kPatchMinor = 0;
inline constexpr u32 kPatchHeaderSize = 64;

struct PatchChange {
    std::string path;
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    bool delta = false;
    u64 raw_size = 0;
    Hash128 product_hash;
};

struct PatchRemoval {
    std::string path;
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
};

struct PatchManifest {
    u16 major = kPatchMajor;
    u16 minor = kPatchMinor;
    u64 sequence = 0;         // 1-based position in the chain
    u64 base_build_id = 0;    // build id of the layer this patch applies to
    u64 pak_build_id = 0;     // build id of this patch pak
    Hash128 pak_digest;       // digest of the complete patch pak image
    Hash128 parent_chain_hash; // previous manifest's chain_hash, zero for patch 1
    Hash128 chain_hash;       // hash of the payload; set by encode/parse
    std::string package;
    std::string platform;
    std::vector<PatchChange> changes;   // sorted by path
    std::vector<PatchRemoval> removals; // sorted by path
};

// Canonical encoding. Sorts changes/removals by path, validates identities and
// paths, and sets manifest.chain_hash. The result is deterministic.
[[nodiscard]] std::vector<u8> encode_patch_manifest(PatchManifest& manifest,
                                                    std::string* error = nullptr);
[[nodiscard]] bool parse_patch_manifest(std::span<const u8> bytes, PatchManifest& manifest,
                                        std::string* error = nullptr);

// Validates sequence numbers, base links, and parent hashes. `base_build_id`
// is the build id of the base pak at the start of the chain.
[[nodiscard]] bool validate_patch_chain(std::span<const PatchManifest> chain, u64 base_build_id,
                                        std::string* error = nullptr);

[[nodiscard]] const PatchChange* find_patch_change(const PatchManifest& manifest,
                                                   std::string_view path);
[[nodiscard]] bool patch_removes_path(const PatchManifest& manifest, std::string_view path);

} // namespace whale::asset
