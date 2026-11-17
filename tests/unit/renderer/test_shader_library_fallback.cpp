
// permutation, resolution falls through to later named libraries. Whale's
// ShaderLibrary resolves fragment modules by prefix; the opt-in fallback list
// is tested here without a GPU device.

#include "test_framework.h"
#include "whale/renderer/ShaderLibrary.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace whale;
using namespace whale::renderer;

namespace {

struct ScopedDir {
    fs::path path;
    explicit ScopedDir(const char* name) {
        path = fs::temp_directory_path() / (std::string("whale_shader_fallback_") + name);
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~ScopedDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const std::string& file) {
        std::ofstream out(path / file, std::ios::binary);
        out << "spv";
    }
};

} // namespace

TEST_CASE(shader_library_fallback_falls_through_to_later_prefix) {
    ScopedDir dir("fallthrough");
    dir.write("secondary.7.frag.spv");
    dir.write("tertiary.7.frag.spv");

    const std::vector<std::string> fallbacks{"secondary", "tertiary"};
    const auto resolved =
        ShaderLibrary::resolve_fragment_path(dir.path, "primary", fallbacks, 7u);
    CHECK(resolved.filename() == "secondary.7.frag.spv");

    // Falling through skips an absent middle entry.
    const std::vector<std::string> with_missing{"missing", "tertiary"};
    const auto skipped =
        ShaderLibrary::resolve_fragment_path(dir.path, "primary", with_missing, 7u);
    CHECK(skipped.filename() == "tertiary.7.frag.spv");
}

TEST_CASE(shader_library_fallback_prefers_primary_and_keeps_error_path) {
    ScopedDir dir("primary");
    dir.write("primary.3.frag.spv");
    dir.write("fallback.3.frag.spv");

    const std::vector<std::string> fallbacks{"fallback"};
    const auto resolved =
        ShaderLibrary::resolve_fragment_path(dir.path, "primary", fallbacks, 3u);
    CHECK(resolved.filename() == "primary.3.frag.spv");

    // With no candidate present the primary path is returned, so error logs
    // still name the module the caller expected.
    const auto missing =
        ShaderLibrary::resolve_fragment_path(dir.path, "primary", fallbacks, 99u);
    CHECK(missing.filename() == "primary.99.frag.spv");

    // Empty fallback list is the v1 single-library behavior.
    const std::vector<std::string> none{};
    const auto v1 = ShaderLibrary::resolve_fragment_path(dir.path, "primary", none, 3u);
    CHECK(v1.filename() == "primary.3.frag.spv");
}
