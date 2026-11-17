// FormatMagic.h - the single definition of every on-disk magic number.
//
// Why this file exists: magics used to be spelled at each writer and reader, in four different styles
// (`{'E','L','N','S'}` arrays, `0x4D4C4857` integers, `"ELNPAK"` strings, and `&[u8; 8]` literals in the
// Rust tools). When the project was renamed, a text pass could see the strings and the integers but not the
// character arrays, so the scene writer and the scene reader ended up disagreeing about the magic and every
// `load_scene` failed while nothing failed to compile. Two formats also shared one magic.
//
// The rule now: every binary magic is declared once here, every writer and reader refers to an entry, and
// `tests/unit/core/test_format_magic.cpp` asserts the properties that keep them apart - prefix, width and
// global uniqueness. Adding a format means adding one line here, not inventing four bytes at a call site.

#pragma once

#include "whale/core/Config.h"

#include <array>
#include <string_view>

namespace whale::format {

// Longest magic in use. The eight-byte formats spell out their name (`WHLMANIF`, `WHLPATCH`); the
// four-byte ones are a compact tag (`WHLM`, `WHLT`). Zero padding keeps one array type for both.
inline constexpr usize kMaxMagicBytes = 8;

// `WHL` is the three-letter form of the project name, and it deliberately stays three letters: the
// four-byte and eight-byte headers were sized around it, so spelling `WHALE` would grow every header
// and silently move every field after the magic.
inline constexpr std::array<u8, 3> kBrandPrefix = {'W', 'H', 'L'};

// A binary magic. `size` is the width the format writes; the remaining bytes of `bytes` stay zero so a
// four-byte and an eight-byte magic can be compared byte by byte with the same helper.
struct MagicEntry {
    std::array<u8, kMaxMagicBytes> bytes{};
    u8 size = 0;
    std::string_view name;
    // A magic that predates the WHL prefix. Kept so existing files still load, and flagged so the test can
    // allow it explicitly instead of quietly loosening the prefix rule for everything.
    bool legacy = false;
    // A longer magic whose first four bytes equal this four-byte magic. A parser only ever compares the
    // width it declares, so `WHLM` and `WHLMANIF` are not ambiguous - but the relation has to be declared
    // here rather than left implicit, so a *new* accidental overlap still fails the uniqueness test.
    std::string_view prefix_peer;
};

// `-Wmissing-designated-field-initializers` (and -Werror) rejects a partially designated initializer, and a
// registry entry that lists every defaulted field is unreadable, so entries are built through these two
// factories instead. Four-byte entries spell their tag letter by letter; eight-byte ones carry the array.
[[nodiscard]] constexpr MagicEntry magic4(std::string_view name, u8 byte0, u8 byte1, u8 byte2, u8 byte3,
                                          std::string_view prefix_peer = {}, bool legacy = false) {
    MagicEntry entry;
    entry.bytes = {byte0, byte1, byte2, byte3};
    entry.size = 4;
    entry.name = name;
    entry.prefix_peer = prefix_peer;
    entry.legacy = legacy;
    return entry;
}

[[nodiscard]] constexpr MagicEntry magic8(std::string_view name, std::array<u8, 8> bytes) {
    MagicEntry entry;
    entry.bytes = bytes;
    entry.size = 8;
    entry.name = name;
    return entry;
}

// Cooked mesh and texture payloads. Four bytes so they can be read as a little-endian u32. Their four
// bytes are also the start of an eight-byte magic (WHLMANIF, WHLTHM1); that is declared here because a
// parser only ever compares the width it declares, so the overlap is harmless but must stay visible.
inline constexpr MagicEntry kCookedMesh = magic4("cooked-mesh", 'W', 'H', 'L', 'M', "asset-manifest");
inline constexpr MagicEntry kCookedTexture = magic4("cooked-texture", 'W', 'H', 'L', 'T', "thumbnail");
// Strata page archive. Was WHLS, which collided with the scene serialisation magic at the same width: a
// cooked page archive and a saved scene started with the same four bytes.
inline constexpr MagicEntry kStrata = magic4("strata-archive", 'W', 'H', 'L', 'A');
inline constexpr MagicEntry kVirtualTexture = magic4("virtual-texture", 'W', 'H', 'L', 'V');
inline constexpr MagicEntry kDelta = magic4("asset-delta", 'W', 'H', 'L', 'D');
inline constexpr MagicEntry kNavMesh = magic4("navmesh", 'W', 'H', 'L', 'N');
inline constexpr MagicEntry kBehaviorTree = magic4("behavior-tree", 'W', 'H', 'L', 'B');
// Emitter was WHLP, sharing all four bytes with the WHLPAK prefix at the same width.
inline constexpr MagicEntry kEmitter = magic4("particle-emitter", 'W', 'H', 'L', 'E');
// Glint surface cards. Spelled KRDS before the rename and kept byte-for-byte so existing card files load;
// flagged legacy instead of being silently rewritten.
inline constexpr MagicEntry kGlintCards = magic4("glint-cards", 'K', 'R', 'D', 'S', {}, true);

// Scene save files. Four bytes, also the start of the cooked sequence magic.
inline constexpr MagicEntry kScene = magic4("scene", 'W', 'H', 'L', 'S', "sequence-cooked");
inline constexpr MagicEntry kPak = magic8("pak", {'W', 'H', 'L', 'P', 'A', 'K', 0, 0});
inline constexpr MagicEntry kPatchManifest = magic8("patch-manifest", {'W', 'H', 'L', 'P', 'A', 'T', 'C', 'H'});
inline constexpr MagicEntry kManifest = magic8("asset-manifest", {'W', 'H', 'L', 'M', 'A', 'N', 'I', 'F'});
// The tail is CR, LF then 0x1A (a text-file terminator kept from the original header layout).
inline constexpr MagicEntry kSequenceCooked = magic8("sequence-cooked", {'W', 'H', 'L', 'S', 'Q', 13, 10, 26});
inline constexpr MagicEntry kThumbnail = magic8("thumbnail", {'W', 'H', 'L', 'T', 'H', 'M', '1', 0});
// Deterministic replay tape: recorded intents plus the state hash at each
// checkpoint. Four bytes like the scene and navmesh tags; `WHLR` is not a prefix
// of any eight-byte magic.
inline constexpr MagicEntry kReplayTape = magic4("replay-tape", 'W', 'H', 'L', 'R');
// Cutscene container: an ordered run of encoded still frames plus an optional
// WAV track. Eight bytes so a truncated header cannot be mistaken for a still.
inline constexpr MagicEntry kCutscene = magic8("cutscene", {'W', 'H', 'L', 'C', 'I', 'N', 'E', '1'});

// Every binary magic, in one place. Uniqueness is asserted over this list, which is the property that
// actually matters: a loader must never accept a file of the wrong type.
inline constexpr std::array<MagicEntry, 17> kBinaryMagics = {
    kCookedMesh, kCookedTexture, kStrata,      kVirtualTexture, kDelta,      kNavMesh, kBehaviorTree, kEmitter,
    kGlintCards, kScene,         kPak,         kPatchManifest,  kManifest,   kSequenceCooked, kThumbnail,
    kReplayTape, kCutscene,
};

// Text formats. These are sidecar headers, not binary blobs, so they are matched as strings.
inline constexpr std::string_view kAssetMeta = "whalemeta";
inline constexpr std::string_view kMaterialGraph = "whalemat";
inline constexpr std::string_view kMaterialInstance = "matinst";
inline constexpr std::string_view kPrefab = "whaleprefab";
inline constexpr std::string_view kPrefabScene = "whaleprefabstate";

inline constexpr std::array<std::string_view, 5> kTextMagics = {
    kAssetMeta, kMaterialGraph, kMaterialInstance, kPrefab, kPrefabScene};

// The little-endian u32 view of a four-byte magic: `{'W','H','L','M'}` becomes 0x4D4C4857, which is what
// the integer-typed headers store. Reading the bytes in order (not reversing the word) keeps the value
// identical to what a hex dump shows.
[[nodiscard]] constexpr u32 magic_u32(const MagicEntry& entry) {
    return static_cast<u32>(entry.bytes[0]) | (static_cast<u32>(entry.bytes[1]) << 8u) |
           (static_cast<u32>(entry.bytes[2]) << 16u) | (static_cast<u32>(entry.bytes[3]) << 24u);
}

// The fixed-width byte array a writer stores, sized to the entry. Used by the formats that copy the magic
// into a `std::array`; the four-byte u32 formats use `magic_u32` instead.
template <usize N>
[[nodiscard]] constexpr std::array<u8, N> magic_bytes(const MagicEntry& entry) {
    std::array<u8, N> out{};
    for (usize index = 0; index < N && index < entry.bytes.size(); ++index) {
        out[index] = entry.bytes[index];
    }
    return out;
}

// The same bytes as `char`, for the formats that stream the magic through `std::istream::read`.
template <usize N>
[[nodiscard]] constexpr std::array<char, N> magic_chars(const MagicEntry& entry) {
    std::array<char, N> out{};
    for (usize index = 0; index < N && index < entry.bytes.size(); ++index) {
        out[index] = static_cast<char>(entry.bytes[index]);
    }
    return out;
}

} // namespace whale::format
