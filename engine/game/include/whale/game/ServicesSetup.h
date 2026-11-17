#pragma once

#include "whale/platform/Achievements.h"

#include <filesystem>
#include <string>

namespace whale::game {

// The catalog a build ships when no authored manifest is present, plus the JSON
// manifest reader. Keeping both here means a project can start with the built-in
// set (so achievements are visibly working on the first run) and graduate to an
// authored `services.json` without touching gameplay code.
//
// Manifest format (unknown keys are ignored so a newer content pipeline can add
// fields without breaking an older build):
//
//   {
//     "achievements": [
//       { "id": "first_jump", "name": "Up We Go", "description": "Jump once.",
//         "hidden": false }
//     ],
//     "stats": [
//       { "id": "jumps", "kind": "int", "default": 0 },
//       { "id": "distance", "kind": "float", "default": 0 }
//     ]
//   }
[[nodiscard]] platform::ServicesCatalog make_default_services_catalog();

// Parses a manifest. `out` is only modified on success, so a bad manifest cannot
// leave the caller with a half-loaded catalog.
[[nodiscard]] bool load_services_catalog(const std::filesystem::path& path,
                                         platform::ServicesCatalog& out, std::string* error = nullptr);
[[nodiscard]] bool parse_services_catalog(std::string_view text, platform::ServicesCatalog& out,
                                          std::string* error = nullptr);

// Player progress lives next to the save slots, not next to the content, so a
// packaged build never writes into its install directory's content tree.
[[nodiscard]] std::filesystem::path default_services_state_path();

} // namespace whale::game
