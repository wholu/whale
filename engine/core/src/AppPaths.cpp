#include "whale/core/AppPaths.h"

#include <cstdlib>
#include <string>

namespace whale::core {
namespace {

[[nodiscard]] std::string environment(const char* name) {
#if defined(_WIN32)
    // getenv is marked deprecated by the MSVC CRT and the project builds with
    // -Werror; _dupenv_s is the CRT-endorsed alternative.
    char* value = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return {};
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string{};
#endif
}

[[nodiscard]] bool same_path(const std::filesystem::path& lhs, const std::filesystem::path& rhs) {
    return lhs.lexically_normal() == rhs.lexically_normal();
}

} // namespace

std::filesystem::path bundle_resources_directory(const std::filesystem::path& executable) {
    if (executable.empty()) {
        return {};
    }
    // <X>.app/Contents/MacOS/<exe>. Compare names, not the whole path, so the
    // check works for relative argv[0] values and absolute launch paths alike.
    const std::filesystem::path exe_directory = executable.parent_path();
    if (exe_directory.filename() != "MacOS") {
        return {};
    }
    const std::filesystem::path contents = exe_directory.parent_path();
    if (contents.filename() != "Contents") {
        return {};
    }
    const std::filesystem::path bundle = contents.parent_path();
    if (bundle.extension() != ".app") {
        return {};
    }
    return contents / "Resources";
}

std::vector<std::filesystem::path> runtime_directory_candidates(const std::filesystem::path& executable,
                                                                std::string_view leaf) {
    std::vector<std::filesystem::path> candidates;
    const auto append = [&candidates](const std::filesystem::path& root) {
        for (const std::filesystem::path& existing : candidates) {
            if (same_path(existing, root)) {
                return;
            }
        }
        candidates.push_back(root);
    };

    if (const std::filesystem::path bundle = bundle_resources_directory(executable); !bundle.empty()) {
        append(bundle / std::filesystem::path(leaf));
    }
    const std::filesystem::path exe_directory =
        executable.has_parent_path() ? executable.parent_path() : std::filesystem::path(".");
    append(exe_directory / std::filesystem::path(leaf));

    if (candidates.empty()) {
        // Only reachable for an empty `executable` with an empty leaf; keep the
        // contract "never empty" rather than returning a list callers must guard.
        candidates.emplace_back();
    }
    return candidates;
}

std::filesystem::path resolve_runtime_directory(const std::filesystem::path& executable,
                                                std::string_view leaf, std::string_view probe) {
    const std::vector<std::filesystem::path> candidates = runtime_directory_candidates(executable, leaf);
    if (probe.empty()) {
        return candidates.front();
    }
    const std::filesystem::path relative_probe(probe);
    std::error_code error;
    for (const std::filesystem::path& candidate : candidates) {
        if (std::filesystem::exists(candidate / relative_probe, error)) {
            return candidate;
        }
        error.clear();
    }
    return candidates.front();
}

std::filesystem::path user_data_directory(std::string_view app_name) {
    if (app_name.empty()) {
        return {};
    }
    const std::filesystem::path app(app_name);

#if defined(_WIN32)
    // LOCALAPPDATA is per-user and writable without elevation. APPDATA is a
    // roaming fallback; never use the install directory (Program Files is
    // read-only for standard users).
    const std::string local = environment("LOCALAPPDATA");
    if (!local.empty()) {
        return std::filesystem::path(local) / app;
    }
    const std::string roaming = environment("APPDATA");
    if (!roaming.empty()) {
        return std::filesystem::path(roaming) / app;
    }
    return {};
#elif defined(__APPLE__)
    const std::string home = environment("HOME");
    if (home.empty()) {
        return {};
    }
    return std::filesystem::path(home) / "Library" / "Application Support" / app;
#else
    const std::string xdg = environment("XDG_DATA_HOME");
    if (!xdg.empty()) {
        return std::filesystem::path(xdg) / app;
    }
    const std::string home = environment("HOME");
    if (home.empty()) {
        return {};
    }
    return std::filesystem::path(home) / ".local" / "share" / app;
#endif
}

} // namespace whale::core
