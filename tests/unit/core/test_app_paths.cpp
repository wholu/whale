#include "whale/core/AppPaths.h"
#include "test_framework.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

using namespace whale;
using namespace whale::core;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("whale-app-paths-" +
                 std::to_string(static_cast<unsigned long long>(std::hash<std::string>{}(
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))));
        std::filesystem::create_directories(path_);
    }
    ~TempDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path_, code);
    }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void touch(const std::filesystem::path& path) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << "x";
}

} // namespace

TEST_CASE(app_paths_bundle_detection) {
    const std::filesystem::path bundle = "/Applications/whale.app/Contents";
    CHECK(bundle_resources_directory(bundle / "MacOS" / "whale_game") == bundle / "Resources");
    CHECK(bundle_resources_directory("My.app/Contents/MacOS/whale_game") == "My.app/Contents/Resources");

    // Outside a bundle the helper is inert so developer builds keep the
    // beside-the-exe layout.
    CHECK(bundle_resources_directory("whale_game").empty());
    CHECK(bundle_resources_directory("/tmp/build/bin/whale_game").empty());
    CHECK(bundle_resources_directory("/Applications/whale.app/bin/whale_game").empty());
    CHECK(bundle_resources_directory("/Applications/whale/Contents/MacOS/whale_game").empty());
    CHECK(bundle_resources_directory("").empty());
}

TEST_CASE(app_paths_runtime_candidates_are_bundle_first) {
    const std::vector<std::filesystem::path> bundled =
        runtime_directory_candidates("/Games/whale.app/Contents/MacOS/whale_game", "assets");
    REQUIRE(bundled.size() == 2);
    CHECK(bundled[0] == "/Games/whale.app/Contents/Resources/assets");
    CHECK(bundled[1] == "/Games/whale.app/Contents/MacOS/assets");

    const std::vector<std::filesystem::path> portable =
        runtime_directory_candidates("/opt/whale/whale_game", "shaders");
    REQUIRE(portable.size() == 1);
    CHECK(portable[0] == "/opt/whale/shaders");

    // A bare argv[0] resolves next to the current working directory, matching
    // the old executable_directory / "assets" behaviour.
    const std::vector<std::filesystem::path> bare = runtime_directory_candidates("whale_game", "assets");
    REQUIRE(bare.size() == 1);
    CHECK(bare[0] == std::filesystem::path(".") / "assets");
}

TEST_CASE(app_paths_resolve_prefers_existing_probe) {
    TempDirectory temp;
    const std::filesystem::path bundle = temp.path() / "Demo.app" / "Contents";
    const std::filesystem::path exe = bundle / "MacOS" / "whale_game";
    touch(bundle / "Resources" / "assets" / "demo" / "scene.json");

    const std::filesystem::path resolved = resolve_runtime_directory(exe, "assets", "demo/scene.json");
    CHECK(resolved == bundle / "Resources" / "assets");

    // If the bundle copy is missing, the beside-the-exe copy is next.
    touch(bundle / "MacOS" / "shaders" / "pbr.vert.spv");
    CHECK(resolve_runtime_directory(exe, "shaders", "pbr.vert.spv") == bundle / "MacOS" / "shaders");

    // Nothing matches: return the highest-priority candidate so the caller's
    // own diagnostics and compile-time fallback still run.
    CHECK(resolve_runtime_directory(exe, "cooked", "manifest.whalebin") == bundle / "Resources" / "cooked");
    CHECK(resolve_runtime_directory(exe, "cooked") == bundle / "Resources" / "cooked");
}

TEST_CASE(app_paths_user_data_directory) {
    const std::filesystem::path data = user_data_directory("whale");
    REQUIRE(!data.empty());
    CHECK(data.is_absolute());
    CHECK(data.filename() == "whale");
    CHECK(user_data_directory("").empty());
}
