#include "whale/game/SavePaths.h"

#include <charconv>
#include <cstdlib>
#include <system_error>
#include <utility>

namespace whale::game {
namespace {

[[nodiscard]] std::optional<std::string> lookup(const EnvironmentLookup& env, std::string_view name) {
    if (!env) {
        return std::nullopt;
    }
    std::optional<std::string> value = env(name);
    if (!value.has_value() || value->empty()) {
        return std::nullopt;
    }
    return value;
}

[[nodiscard]] std::string read_environment(const char* name) {
#if defined(_WIN32)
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

} // namespace

EnvironmentLookup environment_from(EnvironmentMap values) {
    return [values = std::move(values)](std::string_view name) -> std::optional<std::string> {
        const auto iterator = values.find(name);
        if (iterator == values.end()) {
            return std::nullopt;
        }
        return iterator->second;
    };
}

EnvironmentLookup process_environment() {
    return [](std::string_view name) -> std::optional<std::string> {
        const std::string owned(name);
        std::string value = read_environment(owned.c_str());
        if (value.empty()) {
            return std::nullopt;
        }
        return value;
    };
}

SavePlatform host_save_platform() noexcept {
#if defined(_WIN32)
    return SavePlatform::Windows;
#elif defined(__APPLE__)
    return SavePlatform::Macos;
#else
    return SavePlatform::Linux;
#endif
}

std::optional<std::filesystem::path> user_data_root(SavePlatform platform, const EnvironmentLookup& env) {
    switch (platform) {
    case SavePlatform::Windows:
        if (const auto appdata = lookup(env, "APPDATA")) {
            return std::filesystem::path(*appdata) / "whale";
        }
        if (const auto local = lookup(env, "LOCALAPPDATA")) {
            return std::filesystem::path(*local) / "whale";
        }
        return std::nullopt;
    case SavePlatform::Macos:
        if (const auto home = lookup(env, "HOME")) {
            return std::filesystem::path(*home) / "Library" / "Application Support" / "whale";
        }
        return std::nullopt;
    case SavePlatform::Linux:
        if (const auto xdg = lookup(env, "XDG_DATA_HOME")) {
            const std::filesystem::path xdg_path(*xdg);
            // The XDG spec says relative values must be ignored. has_root_directory
            // keeps the check meaningful when the path parses on another host.
            if (xdg_path.is_absolute() || xdg_path.has_root_directory()) {
                return xdg_path / "whale";
            }
        }
        if (const auto home = lookup(env, "HOME")) {
            return std::filesystem::path(*home) / ".local" / "share" / "whale";
        }
        return std::nullopt;
    }
    return std::nullopt;
}

std::filesystem::path save_directory(SavePlatform platform, const EnvironmentLookup& env) {
    if (const auto override = lookup(env, "WHALE_SAVE_DIR")) {
        return std::filesystem::path(*override);
    }
    if (const auto root = user_data_root(platform, env)) {
        return *root / "saves";
    }
    return std::filesystem::path("saves");
}

std::filesystem::path settings_path(SavePlatform platform, const EnvironmentLookup& env) {
    switch (platform) {
    case SavePlatform::Windows:
        if (const auto appdata = lookup(env, "APPDATA")) {
            return std::filesystem::path(*appdata) / "whale" / "settings.json";
        }
        if (const auto local = lookup(env, "LOCALAPPDATA")) {
            return std::filesystem::path(*local) / "whale" / "settings.json";
        }
        break;
    case SavePlatform::Macos:
        if (const auto home = lookup(env, "HOME")) {
            return std::filesystem::path(*home) / "Library" / "Application Support" / "whale" /
                   "settings.json";
        }
        break;
    case SavePlatform::Linux:
        if (const auto xdg = lookup(env, "XDG_CONFIG_HOME")) {
            const std::filesystem::path xdg_path(*xdg);
            if (xdg_path.is_absolute() || xdg_path.has_root_directory()) {
                return xdg_path / "whale" / "settings.json";
            }
        }
        if (const auto home = lookup(env, "HOME")) {
            return std::filesystem::path(*home) / ".config" / "whale" / "settings.json";
        }
        break;
    }
    return std::filesystem::path("saves") / "settings.json";
}

std::filesystem::path default_save_directory() {
    return save_directory(host_save_platform(), process_environment());
}

std::filesystem::path default_settings_path() {
    return settings_path(host_save_platform(), process_environment());
}

std::filesystem::path slot_file(const std::filesystem::path& directory, u32 slot) {
    return directory / ("slot" + std::to_string(slot) + ".json");
}

bool parse_slot_file(const std::filesystem::path& path, u32& slot) {
    const std::string filename = path.filename().string();
    constexpr std::string_view prefix = "slot";
    constexpr std::string_view suffix = ".json";
    if (filename.size() <= prefix.size() + suffix.size()) {
        return false;
    }
    if (filename.compare(0, prefix.size(), prefix.data(), prefix.size()) != 0) {
        return false;
    }
    if (filename.compare(filename.size() - suffix.size(), suffix.size(), suffix.data(), suffix.size()) != 0) {
        return false;
    }
    const std::string_view digits(filename.data() + prefix.size(),
                                  filename.size() - prefix.size() - suffix.size());
    if (digits.empty()) {
        return false;
    }
    u32 parsed = 0;
    const char* begin = digits.data();
    const char* end = begin + digits.size();
    const auto result = std::from_chars(begin, end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) {
        return false;
    }
    slot = parsed;
    return true;
}

} // namespace whale::game
