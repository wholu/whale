// test_glint.cpp - the remaining glint cases, split out by the module-layout
// split lane. The shared helpers come from test_glint_shared.h.

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/LightDirection.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace whale;

#include "unit/renderer/test_glint_shared.h"

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/LightDirection.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace whale;

TEST_CASE(glint_debug_view_ids_are_unique) {
#if defined(WHALE_TEST_ASSET_DIR)
    const std::filesystem::path shader_path =
        std::filesystem::path(test::absolute_path(WHALE_TEST_ASSET_DIR)).parent_path() /
        "shaders" / "glsl" / "deferred_light.comp";
#else
    const std::filesystem::path shader_path = "shaders/glsl/deferred_light.comp";
#endif
    std::ifstream file(shader_path, std::ios::binary);
    REQUIRE(file.good());
    const std::string source{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};
    REQUIRE(!source.empty());

    std::vector<u32> ids;
    const std::string token = "debug ==";
    usize position = 0;
    while (true) {
        const usize found = source.find(token, position);
        if (found == std::string::npos) {
            break;
        }
        usize cursor = found + token.size();
        while (cursor < source.size() && (source[cursor] == ' ' || source[cursor] == '\t')) {
            ++cursor;
        }
        REQUIRE(cursor < source.size());
        REQUIRE(source[cursor] >= '0');
        REQUIRE(source[cursor] <= '9');
        ids.push_back(static_cast<u32>(std::strtoul(source.c_str() + cursor, nullptr, 10)));
        position = cursor + 1u;
    }
    REQUIRE(ids.size() >= 14u);
    const std::set<u32> unique(ids.begin(), ids.end());
    CHECK(unique.size() == ids.size());
    // Umbra keeps 12; Glint validity moved to the next free id (18).
    CHECK(unique.count(12u) == 1u);
    CHECK(unique.count(18u) == 1u);
    std::printf("    deferred debug view ids: %zu branches, %zu unique\n", ids.size(),
                unique.size());
}

