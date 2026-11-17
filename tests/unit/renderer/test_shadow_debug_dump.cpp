// tests for the opt-in, CPU-only shadow-setup debug dump harness.
//



#include "whale/renderer/ShadowDebugDump.h"

#include "umbra/PagedShadowMap.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::umbra;

namespace {

namespace fs = std::filesystem;

using PageKeyTuple = std::tuple<u32, u32, i32, i32>;

PageKeyTuple key_tuple(const PageKey& key) {
    return {key.clipmap, key.level, key.x, key.y};
}

ShadowCameraView test_camera(Vec3 position = {0.0f, 3.0f, 10.0f}) {
    ShadowCameraView camera;
    camera.position = position;
    camera.forward = normalize(Vec3{0.0f, -0.2f, -1.0f});
    camera.right = normalize(cross(camera.forward, Vec3::unit_y()));
    camera.up = cross(camera.right, camera.forward);
    camera.tan_half_fov_y = std::tan(radians(55.0f) * 0.5f);
    camera.aspect = 16.0f / 9.0f;
    camera.near_plane = 0.1f;
    camera.far_plane = 200.0f;
    return camera;
}

UmbraFrameInput make_input(u64 frame, Vec3 position = {0.0f, 3.0f, 10.0f}) {
    UmbraFrameInput input;
    input.camera = test_camera(position);
    input.light_travel_direction = normalize(Vec3{0.35f, -0.9f, -0.2f});
    input.frame_index = frame;
    return input;
}

UmbraConfig test_config(u32 pages = kDefaultPhysicalPages) {
    UmbraConfig config;
    config.physical_pages = pages;
    config.max_distance = 120.0f;
    return config;
}

UmbraFramePlan make_forced_plan(u32 pages = 512u) {
    PagedShadowMap atlas;
    atlas.configure(test_config(pages));
    (void)atlas.build_frame(make_input(0));
    UmbraFrameInput input = make_input(1);
    input.light_changed = true;
    return atlas.build_frame(input);
}

fs::path temp_root(const char* name) {
    const fs::path path = fs::temp_directory_path() / "whale-shadow-debug-dump-tests" / name;
    std::error_code error;
    fs::remove_all(path, error);
    // Deliberately do not create it: the unarmed/no-op case asserts the root stays absent.
    return path;
}

std::string read_file(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void write_stale(const fs::path& path) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << "stale\n";
}

std::vector<std::string> section_lines(const std::string& text, const char* section) {
    std::vector<std::string> lines;
    const std::string header = std::string("[") + section + "]";
    bool inside = false;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.front() == '[') {
            inside = line == header;
            continue;
        }
        if (inside && !line.empty() && line.front() != '#') {
            lines.push_back(line);
        }
    }
    return lines;
}

std::tuple<i32, i32, i32, i32> parse_request_key(const std::string& line) {
    const std::size_t position = line.find(" key=");
    if (position == std::string::npos) {
        return {9999, 9999, 9999, 9999};
    }
    i32 clipmap = 0;
    i32 level = 0;
    i32 x = 0;
    i32 y = 0;
    std::istringstream stream(line.substr(position + 5));
    char comma = '\0';
    if (!(stream >> clipmap >> comma >> level >> comma >> x >> comma >> y) || comma != ',') {
        return {9998, 9998, 9998, 9998};
    }
    return {clipmap, level, x, y};
}

std::tuple<i32, i32, i32, i32> parse_draw_key(const std::string& line) {
    std::istringstream stream(line);
    std::vector<std::string> fields;
    std::string field;
    while (stream >> field) {
        fields.push_back(field);
    }
    if (fields.size() < 6u) {
        return {9999, 9999, 9999, 9999};
    }
    return {std::stoi(fields[3]), std::stoi(fields[2]), std::stoi(fields[4]), std::stoi(fields[5])};
}

} // namespace

TEST_CASE(shadow_dump_identical_plans_are_byte_identical) {
    const fs::path root_a = temp_root("identical_a");
    const fs::path root_b = temp_root("identical_b");

    PagedShadowMap atlas_a;
    PagedShadowMap atlas_b;
    atlas_a.configure(test_config(256u));
    atlas_b.configure(test_config(256u));
    (void)atlas_a.build_frame(make_input(0));
    (void)atlas_b.build_frame(make_input(0));
    UmbraFrameInput input_a = make_input(1);
    UmbraFrameInput input_b = make_input(1);
    input_a.light_changed = true;
    input_b.light_changed = true;
    // Distinct objects at distinct addresses, identical values.
    const UmbraFramePlan plan_a = atlas_a.build_frame(input_a);
    const UmbraFramePlan plan_b = atlas_b.build_frame(input_b);
    REQUIRE(!plan_a.pages.empty());
    REQUIRE(plan_a.pages.size() == plan_b.pages.size());

    ShadowDebugDump dump_a(ShadowDebugDumpConfig{root_a, {}});
    ShadowDebugDump dump_b(ShadowDebugDumpConfig{root_b, {}});
    CHECK(dump_a.arm("same"));
    CHECK(dump_b.arm("same"));
    CHECK(dump_a.dump_frame(plan_a) == ShadowDebugDumpStatus::Written);
    CHECK(dump_b.dump_frame(plan_b) == ShadowDebugDumpStatus::Written);

    const fs::path artifact_a = root_a / "same" / "renderer_000.txt";
    const fs::path artifact_b = root_b / "same" / "renderer_000.txt";
    REQUIRE(fs::exists(artifact_a));
    REQUIRE(fs::exists(artifact_b));
    CHECK(read_file(artifact_a) == read_file(artifact_b));
    CHECK(read_file(root_a / "same" / "manifest.txt") == read_file(root_b / "same" / "manifest.txt"));
}

TEST_CASE(shadow_dump_moving_object_changes_only_invalidated_draw_lines) {
    const fs::path root = temp_root("moving");

    PagedShadowMap clean_atlas;
    clean_atlas.configure(test_config(512u));
    (void)clean_atlas.build_frame(make_input(0));
    const UmbraFramePlan clean_plan = clean_atlas.build_frame(make_input(1));

    PagedShadowMap moved_atlas;
    moved_atlas.configure(test_config(512u));
    (void)moved_atlas.build_frame(make_input(0));
    UmbraFrameInput moved_input = make_input(1);
    const AABB caster = AABB::from_min_max({-1.0f, 0.0f, 5.0f}, {1.0f, 2.0f, 7.0f});
    moved_input.moving_bounds = std::span<const AABB>(&caster, 1);
    const UmbraFramePlan moved_plan = moved_atlas.build_frame(moved_input);

    REQUIRE(clean_plan.pages.empty());
    REQUIRE(moved_plan.stats.invalidations > 0u);
    REQUIRE(!moved_plan.pages.empty());

    ShadowDebugDump dump(ShadowDebugDumpConfig{root, {}});
    CHECK(dump.arm("clean"));
    CHECK(dump.dump_frame(clean_plan) == ShadowDebugDumpStatus::Written);
    CHECK(dump.arm("moved"));
    CHECK(dump.dump_frame(moved_plan) == ShadowDebugDumpStatus::Written);

    std::vector<std::string> clean_draws =
        section_lines(read_file(root / "clean" / "renderer_000.txt"), "mesh_draw_commands");
    std::vector<std::string> moved_draws =
        section_lines(read_file(root / "moved" / "renderer_000.txt"), "mesh_draw_commands");
    std::sort(clean_draws.begin(), clean_draws.end());
    std::sort(moved_draws.begin(), moved_draws.end());
    std::vector<std::string> added;
    std::vector<std::string> removed;
    std::set_difference(moved_draws.begin(), moved_draws.end(), clean_draws.begin(),
                        clean_draws.end(), std::back_inserter(added));
    std::set_difference(clean_draws.begin(), clean_draws.end(), moved_draws.begin(),
                        moved_draws.end(), std::back_inserter(removed));
    CHECK(removed.empty());
    REQUIRE(added.size() == moved_plan.pages.size());

    std::set<PageKeyTuple> expected;
    for (const UmbraPageDraw& page : moved_plan.pages) {
        expected.insert(key_tuple(page.key));
    }
    std::set<PageKeyTuple> actual;
    for (const std::string& line : added) {
        const auto key = parse_draw_key(line);
        actual.emplace(static_cast<u32>(std::get<0>(key)), static_cast<u32>(std::get<1>(key)),
                       std::get<2>(key), std::get<3>(key));
    }
    CHECK(actual == expected);
}

TEST_CASE(shadow_dump_label_sanitization_and_frame_fallback) {
    CHECK(ShadowDebugDump::sanitize_label("../escape") == "");
    CHECK(ShadowDebugDump::sanitize_label("..") == "");
    CHECK(ShadowDebugDump::sanitize_label(".") == "");
    CHECK(ShadowDebugDump::sanitize_label("...") == "");
    CHECK(ShadowDebugDump::sanitize_label("a/../b") == "");
    CHECK(ShadowDebugDump::sanitize_label("") == "");
    CHECK(ShadowDebugDump::sanitize_label("/absolute") == "");
    CHECK(ShadowDebugDump::sanitize_label("a//b") == "");
    CHECK(ShadowDebugDump::sanitize_label("a\\b") == "");
    CHECK(ShadowDebugDump::sanitize_label("a/../b.txt") == "");
    CHECK(ShadowDebugDump::sanitize_label("nested/valid-1_2.3") == "nested/valid-1_2.3");

    const fs::path root = temp_root("labels");
    const UmbraFramePlan plan = make_forced_plan();
    ShadowDebugDump dump(ShadowDebugDumpConfig{root, {}});

    CHECK(dump.label_directory("../escape") == root / "Frame1");
    CHECK(dump.arm("../escape"));
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Written);
    CHECK(fs::exists(root / "Frame1" / "renderer_000.txt"));
    CHECK(!fs::exists(root.parent_path() / "escape"));

    CHECK(dump.arm(""));
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Written);
    CHECK(fs::exists(root / "Frame2" / "renderer_000.txt"));
    CHECK(dump.frame_counter() == 2u);

    CHECK(dump.arm("nested/valid-1_2.3"));
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Written);
    CHECK(fs::exists(root / "nested" / "valid-1_2.3" / "renderer_000.txt"));
}

TEST_CASE(shadow_dump_next_frame_arming_auto_disarm_and_rearm) {
    const fs::path root = temp_root("arming");
    const UmbraFramePlan plan = make_forced_plan();
    ShadowDebugDump dump(ShadowDebugDumpConfig{root, {}});

    CHECK(!dump.armed());
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Disabled);
    CHECK(!fs::exists(root)); // a strict no-op does not even create the root

    CHECK(dump.arm("frame"));
    CHECK(dump.armed());
    write_stale(root / "frame" / "stale.txt");
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Written);
    CHECK(!dump.armed());
    CHECK(fs::exists(root / "frame" / "renderer_000.txt"));
    CHECK(!fs::exists(root / "frame" / "stale.txt"));
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Disabled);

    write_stale(root / "frame" / "stale.txt");
    CHECK(dump.arm("frame"));
    CHECK(!fs::exists(root / "frame" / "stale.txt")); // re-arm cleared stale files
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Written);

    CHECK(dump.arm("frame"));
    dump.disarm();
    CHECK(!dump.armed());
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Disabled);
}

TEST_CASE(shadow_dump_failed_clear_cancels_dump) {
    const fs::path root = temp_root("clear_failed");
    const UmbraFramePlan plan = make_forced_plan();
    int clear_calls = 0;
    ShadowDebugDumpConfig config{root, {}};
    config.clear_hook = [&clear_calls](const fs::path&) {
        ++clear_calls;
        return false;
    };

    ShadowDebugDump blocked(config);
    CHECK(!blocked.arm("blocked"));
    CHECK(!blocked.armed());
    CHECK(blocked.dump_frame(plan) == ShadowDebugDumpStatus::Disabled);
    CHECK(clear_calls >= 1);
    CHECK(!fs::exists(root / "blocked"));

    // An empty label resolves at dump time; a clear failure there cancels the write too.
    clear_calls = 0;
    ShadowDebugDump fallback(config);
    CHECK(fallback.arm(""));
    CHECK(fallback.armed());
    CHECK(fallback.dump_frame(plan) == ShadowDebugDumpStatus::ClearFailed);
    CHECK(!fallback.armed());
    CHECK(clear_calls == 1);
    CHECK(!fs::exists(root / "Frame1" / "renderer_000.txt"));
}

TEST_CASE(shadow_dump_is_noop_when_unarmed) {
    const fs::path root = temp_root("unarmed");
    const UmbraFramePlan plan = make_forced_plan();
    ShadowDebugDump dump(ShadowDebugDumpConfig{root, {}});

    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Disabled);
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Disabled);
    CHECK(!fs::exists(root / "Frame1"));
    CHECK(dump.frame_counter() == 0u);
}

TEST_CASE(shadow_dump_uniform_fields_and_stable_sorting) {
    const fs::path root = temp_root("uniforms");
    const UmbraFramePlan plan = make_forced_plan();
    ShadowDebugDump dump(ShadowDebugDumpConfig{root, {}});
    CHECK(dump.arm("fields"));
    CHECK(dump.dump_frame(plan) == ShadowDebugDumpStatus::Written);

    const std::string text = read_file(root / "fields" / "renderer_000.txt");
    CHECK(text.find("[requests]") != std::string::npos);
    CHECK(text.find("[mesh_draw_commands]") != std::string::npos);
    CHECK(text.find("[shadow_uniforms]") != std::string::npos);
    CHECK(text.find("csm.level_count=") != std::string::npos);
    CHECK(text.find("csm.physical_pages=") != std::string::npos);
    CHECK(text.find("csm.light_direction=") != std::string::npos);
    CHECK(text.find("csm.pcss_enabled=") != std::string::npos);
    CHECK(text.find("csm.level[0].grid=") != std::string::npos);
    CHECK(text.find("csm.level[0].bias=") != std::string::npos);
    CHECK(text.find("csm.level[0].world_to_clip=") != std::string::npos);
    CHECK(text.find("local_page[") != std::string::npos);
    CHECK(text.find("PageDraw") != std::string::npos);
    CHECK(text.find("CacheEntry") != std::string::npos);

    const auto assert_sorted = [](const std::vector<std::string>& lines, const bool requests) {
        REQUIRE(!lines.empty());
        for (usize index = 1; index < lines.size(); ++index) {
            const auto previous = requests ? parse_request_key(lines[index - 1u])
                                           : parse_draw_key(lines[index - 1u]);
            const auto current = requests ? parse_request_key(lines[index])
                                          : parse_draw_key(lines[index]);
            CHECK(previous <= current);
        }
    };
    assert_sorted(section_lines(text, "requests"), true);
    assert_sorted(section_lines(text, "mesh_draw_commands"), false);
}
