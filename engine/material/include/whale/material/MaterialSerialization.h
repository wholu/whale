#pragma once

#include "whale/material/ClosureModel.h"
#include "whale/material/MaterialGraph.h"

#include <string>
#include <string_view>

namespace whale::material {

// `.whalematerial` text document. The format is deliberately hand rolled and deterministic, in the
// same spirit as the scene JSON writer: no third-party dependency and no locale-dependent output.
//
// v1 is the original graph-only document. v2 appends an explicit closure table (up to four
// closures) and the per-node closure payload. Loading a v1 document is supported and yields an
// empty closure table; the surface graph compiles to exactly the same plan/source as before.
inline constexpr u32 kMaterialDocumentVersion = 2;
inline constexpr u32 kMaterialDocumentMinVersion = 1;
inline constexpr std::string_view kMaterialDocumentFormat = "whalematerial";

// Name used when a material document is embedded in an .whalescene extension block.
inline constexpr std::string_view kLaminaSceneExtension = "lamina.materials";

struct MaterialDocument {
    std::string name = "Material";
    MaterialGraph graph;
    // Closure table. `has_closures` distinguishes an authored empty table from a v1 document.
    ClosureMaterial closures;
    bool has_closures = false;
    u32 version = kMaterialDocumentVersion;
};

// `version` defaults to the current format. Passing 1 writes a graph-only document used by the
// compatibility test (and by callers that need to target an older cooker).
[[nodiscard]] std::string serialize_material_document(
    const MaterialDocument& document, u32 version = kMaterialDocumentVersion);

// Parses and validates the whole document before mutating `document`. Returns false with a
// human-readable error for a malformed or unsupported file.
[[nodiscard]] bool parse_material_document(std::string_view text, MaterialDocument& document,
                                           std::string* error = nullptr);

// .whalescene extension codec. The scene module treats the payload as opaque versioned text.
[[nodiscard]] bool save_lamina_scene_extension(const MaterialDocument& document,
                                               std::string& text);
[[nodiscard]] bool load_lamina_scene_extension(u32 version, std::string_view text,
                                               MaterialDocument& document,
                                               std::string* error = nullptr);

} // namespace whale::material
