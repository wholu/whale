#pragma once

// M17.2 binding manifest: the stable contract between the reflection registry
// and the generated C ABI / C# mirrors. The manifest is intentionally a plain
// value model so tests, the dump tool, and the generator do not depend on a
// JSON library or on reflection internals.

#include "whale/core/Config.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::reflection {
struct TypeInfo;
}

namespace whale::bindgen {

inline constexpr u32 kAbiVersion = 1;
inline constexpr const char* kManifestFormat = "whale-bindgen-manifest/1";

struct Field {
    std::string name;
    // One of the reflection FieldKind names: bool, int8, ..., mat4, string,
    // entity, asset, enum. `auto` and `custom` are rejected by validation.
    std::string kind;
    // Source type name for enum fields (for example "DemoDamageType").
    std::string type_name;
    u32 offset = 0;    // native byte offset from the reflection registry
    u32 size = 0;      // native size of one element
    u32 alignment = 1; // native alignment
    u32 element_count = 1;
    u32 flags = 0; // reflection FieldFlags bits
};

struct Enumerator {
    std::string name;
    i64 value = 0;
};

struct Type {
    std::string name;
    // "struct" or "enum".
    std::string category;
    u64 id = 0;
    u64 schema_hash = 0;
    u32 size = 0;
    u32 alignment = 1;
    u32 flags = 0; // reflection TypeFlags bits
    std::string base;
    std::vector<Field> fields;
    std::vector<Enumerator> enumerators;
};

struct Manifest {
    u32 abi_version = kAbiVersion;
    u64 manifest_hash = 0;
    std::vector<Type> types;

    [[nodiscard]] bool is_enum(const Type& type) const noexcept { return type.category == "enum"; }
};

// Builds a deterministic manifest from registry metadata. The input is not
// mutated; types are sorted by canonical name and then schema hash.
Manifest build_manifest(std::span<const reflection::TypeInfo* const> types);

// FNV-1a over the sorted type names, ids, and schema hashes. This mirrors the
// reflection schema-hash style and changes when any layout or name changes.
u64 compute_manifest_hash(const Manifest& manifest);

// Sorts types and fields into canonical order and recomputes manifest_hash.
void normalize(Manifest& manifest);

// Rejects unsupported boundary types (custom/auto, non-enum type_name, invalid
// spans, pointer-like payloads) and malformed layout. Returns false and fills
// `error` with the first problem.
bool validate_manifest(const Manifest& manifest, std::string& error);

std::string manifest_to_json(const Manifest& manifest);
bool manifest_from_json(std::string_view json, Manifest& manifest, std::string& error);

// ABI layout is computed by the generator, not copied from native offsets, so
// strings can cross as 8-byte opaque handles. Offsets are byte offsets from the
// start of the generated mirror struct.
struct AbiFieldLayout {
    u32 offset = 0;
    u32 size = 0;
    u32 alignment = 1;
};

struct AbiLayout {
    u32 size = 0;
    u32 alignment = 1;
    std::vector<AbiFieldLayout> fields;
};

AbiLayout compute_abi_layout(const Type& type);

struct EmitOptions {
    // Header included by the generated .cpp to see the native C++ types. The
    // production generator will point this at the aggregate bindings header.
    std::string source_include = "BindingFixture.h";
    std::string namespace_name = "Whale.Scripting.Generated";
    // The generated .cpp includes its matching header by file name. Keeping
    // this configurable lets two manifests coexist in one build tree without
    // both naming their header Bindings.g.h.
    std::string header_include = "Bindings.g.h";
    // Prefix for the three C descriptor globals. Two manifests linked into one
    // binary (the bindgen fixture and the gameplay surface) must not collide on
    // whale_bind_types; the accessor names are per type and already unique.
    std::string descriptor_prefix = "whale_";
};

std::string emit_cpp_header(const Manifest& manifest, const EmitOptions& options);
std::string emit_cpp_source(const Manifest& manifest, const EmitOptions& options);
std::string emit_csharp_math(const EmitOptions& options);
std::string emit_csharp_components(const Manifest& manifest, const EmitOptions& options);

// Stable C identifier helpers used by every backend and by tests.
std::string sanitize_identifier(std::string_view value);
std::string pascal_case(std::string_view value);
std::string upper_identifier(std::string_view value);

} // namespace whale::bindgen
