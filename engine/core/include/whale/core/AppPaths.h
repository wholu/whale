#pragma once

#include <filesystem>
#include <string_view>
#include <vector>

namespace whale::core {

// Path helpers shared by shipped Game/Editor builds. They are pure path
// arithmetic (plus an existence probe in the resolve helpers) so they can be
// unit-tested on every host, including CI that never sees macOS.

// Returns `<X>.app/Contents/Resources` when `executable` is a bundle binary at
// `<X>.app/Contents/MacOS/<exe>`. Returns an empty path otherwise, including
// when the executable is a bare relative name. Purely lexical: no filesystem
// access, so a developer build outside a bundle keeps its beside-the-exe layout.
[[nodiscard]] std::filesystem::path bundle_resources_directory(const std::filesystem::path& executable);

// Directories that may hold shipped runtime data (`assets`, `shaders`,
// `cooked`), in priority order:
//   1. the bundle Resources directory, when the executable lives in a .app;
//   2. the executable's own directory (portable Linux tarball / dev tree).
// The result is never empty. `leaf` is appended to each root.
[[nodiscard]] std::vector<std::filesystem::path>
runtime_directory_candidates(const std::filesystem::path& executable, std::string_view leaf);

// Picks the first candidate that contains `probe` (a path relative to the
// candidate). `probe` may be empty, in which case the first candidate wins.
// Returns the first candidate when nothing matches, so callers can keep their
// existing "missing data" diagnostics and compile-time fallbacks.
[[nodiscard]] std::filesystem::path resolve_runtime_directory(const std::filesystem::path& executable,
                                                              std::string_view leaf,
                                                              std::string_view probe = {});

// Per-user writable data directory (never inside the install tree):
//   Windows: %LOCALAPPDATA%/<app>
//   macOS:   $HOME/Library/Application Support/<app>
//   Linux:   $XDG_DATA_HOME/<app>, else $HOME/.local/share/<app>
// Returns an empty path when no environment base is available; callers fall
// back to a cwd-relative path and should warn.
[[nodiscard]] std::filesystem::path user_data_directory(std::string_view app_name);

} // namespace whale::core
