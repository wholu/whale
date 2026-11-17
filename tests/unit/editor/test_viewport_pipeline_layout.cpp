#include "whale/core/Config.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace whale;

namespace {

std::string read_source(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// Highest descriptor set index declared by `layout(set = N, ...)` in a shader.
u32 highest_declared_set(const std::string& source) {
    const std::string token = "layout(set = ";
    usize cursor = 0;
    u32 highest = 0;
    bool any = false;
    while (true) {
        const usize found = source.find(token, cursor);
        if (found == std::string::npos) {
            break;
        }
        usize value = found + token.size();
        u32 set = 0;
        bool digits = false;
        while (value < source.size() && std::isdigit(static_cast<unsigned char>(source[value]))) {
            set = set * 10u + static_cast<u32>(source[value] - '0');
            digits = true;
            ++value;
        }
        if (digits) {
            highest = any ? std::max(highest, set) : set;
            any = true;
        }
        cursor = value;
    }
    return any ? highest : 0u;
}

// Number of entries in the `pbr_layouts[]` initializer of the editor viewport.
u32 pbr_layout_entry_count(const std::string& source) {
    const std::string token = "const rhi::DescriptorSetLayout* pbr_layouts[] = {";
    const usize found = source.find(token);
    if (found == std::string::npos) {
        return 0;
    }
    usize cursor = found + token.size();
    u32 entries = 1;
    u32 depth = 0;
    for (; cursor < source.size(); ++cursor) {
        const char character = source[cursor];
        if (character == '(') {
            ++depth;
        } else if (character == ')') {
            depth = depth > 0 ? depth - 1 : 0;
        } else if (character == '}' && depth == 0) {
            break;
        } else if (character == ',' && depth == 0) {
            ++entries;
        }
    }
    return entries;
}

} // namespace

// The editor viewport reuses the forward pbr.frag module, which declares the
// AmbientVolume field at set 6 (sets 4/5 are the VTEX/bindless permutations). A
// pipeline layout that stops at set 3 creates every PBR pipeline with validation
// errors and leaves the set-6 draw undefined. This guards the chain length and
// the set-6 bind without needing a Vulkan device.
TEST_CASE(editor_viewport_pbr_layout_covers_every_shader_set) {
#if defined(WHALE_TEST_ASSET_DIR)
    const std::filesystem::path root =
        std::filesystem::path(test::absolute_path(WHALE_TEST_ASSET_DIR)).parent_path();
#else
    const std::filesystem::path root = ".";
#endif
    const std::string shader = read_source(root / "shaders" / "glsl" / "pbr.frag");
    const std::string viewport =
        read_source(root / "engine" / "editor" / "src" / "ViewportRenderer.cpp");
    REQUIRE(!shader.empty());
    REQUIRE(!viewport.empty());

    const u32 shader_sets = highest_declared_set(shader) + 1u;
    CHECK(shader_sets == 7u);
    CHECK(shader.find("uniform AmbientVolumeParams") != std::string::npos);

    const u32 layout_entries = pbr_layout_entry_count(viewport);
    CHECK(layout_entries == shader_sets);
    CHECK(viewport.find("ambient_volumes_->descriptor_layout()") != std::string::npos);
    CHECK(viewport.find("bind_descriptor_set(6") != std::string::npos);
    std::printf("    editor pbr layout: %u shader sets, %u pipeline-layout entries\n", shader_sets,
                layout_entries);
}
