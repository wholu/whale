#pragma once

#include "whale/asset/CookedMesh.h"
#include "whale/core/FormatMagic.h"
#include "whale/asset/Hash.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// Glint L2 surface-cache cards, cooked offline into a .kcards product.
//
// A card is an axis-aligned face rectangle of a mesh (or of a merged instance group). Cards are
// generated for the six world axes; each card owns one 128 x 128 surface-cache page. The format is
// our own: a fixed header followed by fixed 96-byte card records, little-endian, deterministic
// byte-for-byte for the same input.
//
// This product carries placement only. Albedo, normal, depth, emissive and lighting are captured
// at runtime, because they depend on the material set, the sun and the neighbouring geometry.
inline constexpr u32 kGlintCardsMagic = format::magic_u32(format::kGlintCards);
inline constexpr u16 kGlintCardsMajor = 1;
inline constexpr u16 kGlintCardsMinor = 0;
inline constexpr u32 kGlintCardsHeaderSize = 128;
inline constexpr u32 kGlintCardsRecordSize = 96;
inline constexpr u32 kGlintCardsPageSize = 128;
inline constexpr u32 kGlintCardsDirections = 6;
inline constexpr u32 kGlintCardsMaxCount = 65536;
inline constexpr f32 kGlintCardsMinFaceArea = 0.01f;
inline constexpr f32 kGlintCardsMergeAreaFraction = 0.05f;

// Facing index, in the order used by the shader and by the card basis table:
//   0 +X, 1 -X, 2 +Y, 3 -Y, 4 +Z, 5 -Z.
enum class GlintCardFacing : u32 {
    PositiveX = 0,
    NegativeX = 1,
    PositiveY = 2,
    NegativeY = 3,
    PositiveZ = 4,
    NegativeZ = 5,
};

struct GlintCard {
    u32 facing = 0;
    u32 instance_count = 1;
    u32 page_size = kGlintCardsPageSize;
    u32 flags = 0;
    Vec3 center{};  // face centre, on the card plane
    f32 depth = 0.0f; // extent along the facing axis (the captured depth range)
    Vec3 axis_u{};  // unit in-plane axis
    f32 extent_u = 0.0f;
    Vec3 axis_v{};  // unit in-plane axis; cross(axis_u, axis_v) == facing normal
    f32 extent_v = 0.0f;
    Vec3 bounds_min{};
    f32 area = 0.0f;
    Vec3 bounds_max{};
    f32 reserved = 0.0f;
};

struct GlintCardSet {
    u16 version_major = kGlintCardsMajor;
    u16 version_minor = kGlintCardsMinor;
    Vec3 bounds_min{};
    Vec3 bounds_max{};
    u32 merged_instances = 1;
    std::vector<GlintCard> cards;

    [[nodiscard]] bool valid() const { return !cards.empty(); }
};

// One cooked mesh instance considered by the generator. `scale` is positive and axis-aligned;
// rotations are intentionally unsupported in L2 (the card axes are world axes). `indices` may be
// empty; the generator then treats every vertex as a point and derives face normals from triangle
// winding where possible.
struct GlintCardSource {
    std::span<const MeshVertex> vertices;
    std::span<const u32> indices;
    Vec3 translate{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

struct GlintCardGenOptions {
    f32 min_face_area = kGlintCardsMinFaceArea;
    f32 merge_area_fraction = kGlintCardsMergeAreaFraction;
    // Triples whose geometric normal points less than this along a face direction do not
    // contribute to that face's rectangle.
    f32 facing_threshold = 0.35f;
};

// Generates the six-direction card set for a mesh instance list. The result is deterministic:
// cards are sorted by facing then by centre/extent, and the same input yields byte-identical
// output. Directions whose accumulated area is below `min_face_area`, or below
// `merge_area_fraction` of the largest direction for merged groups, are dropped.
[[nodiscard]] GlintCardSet generate_glint_cards(std::span<const GlintCardSource> instances,
                                                const GlintCardGenOptions& options = {});

// Convenience overload for one cooked mesh.
[[nodiscard]] GlintCardSet generate_glint_cards(const CookedMesh& mesh,
                                                const GlintCardGenOptions& options = {});

// Canonical in-plane basis for a facing index. `out_u x out_v == normal`.
void glint_card_basis(u32 facing, Vec3& out_u, Vec3& out_v, Vec3& out_normal);

// True when `facing` is a valid index.
[[nodiscard]] bool glint_card_facing_valid(u32 facing);

// Serializes to the .kcards byte layout. Returns an empty vector for an invalid set.
[[nodiscard]] std::vector<u8> encode_glint_cards(const GlintCardSet& set,
                                                 std::string* error = nullptr);

// Parses and validates a .kcards image. Rejects bad magic/version, truncated arrays, a mismatched
// card count or page size, non-finite cards, non-unit bases, and a content-hash mismatch.
[[nodiscard]] bool parse_glint_cards(std::span<const u8> bytes, GlintCardSet& set,
                                     std::string* error = nullptr);
[[nodiscard]] bool load_glint_cards(const std::filesystem::path& path, GlintCardSet& set,
                                    std::string* error = nullptr);

} // namespace whale::asset
