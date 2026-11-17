#include "PbrOptions.h"
#include "test_framework.h"

#include <initializer_list>
#include <string>
#include <vector>

using whale::pbr_sample::Options;
using whale::pbr_sample::parse_options;

namespace {

Options parse_args(std::initializer_list<std::string> args) {
    std::vector<std::string> storage(args);
    std::vector<char*> argv;
    argv.reserve(storage.size());
    for (std::string& argument : storage) {
        argv.push_back(argument.data());
    }
    return parse_options(static_cast<int>(argv.size()), argv.data());
}

} // namespace

TEST_CASE(pbr_options_defaults_remain_stable) {
    const Options options = parse_args({"whale_pbr"});

    CHECK(options.frames == 0);
    CHECK(options.frames_in_flight == 2);
    CHECK(options.width == 1280);
    CHECK(options.height == 720);
    CHECK(options.shadows);
    CHECK(options.auto_exposure);
}

TEST_CASE(pbr_options_cli_dimensions_and_frame_ring_are_clamped) {
    const Options options =
        parse_args({"whale_pbr", "--frames-in-flight", "1", "--width", "32", "--height", "5000"});

    CHECK(options.frames_in_flight == 2);
    CHECK(options.width == 64);
    CHECK(options.height == 4096);
    CHECK(options.bench_width == options.width);
    CHECK(options.bench_height == options.height);
}

TEST_CASE(pbr_options_deterministic_capture_implies_fixed_headless_path) {
    const Options options = parse_args({"whale_pbr", "--deterministic"});

    CHECK(options.headless);
    CHECK(options.frames == 3);
    CHECK(!options.taa);
    CHECK(!options.rivet);
    CHECK(!options.auto_exposure);
}

TEST_CASE(pbr_options_feature_implications_are_preserved) {
    const Options options = parse_args({"whale_pbr", "--gi-probes", "--lux"});

    CHECK(options.gi_probes);
    CHECK(options.glint);
    CHECK(options.lux);
    CHECK(options.deferred);
}

TEST_CASE(pbr_options_prev_palette_flag_implies_geometry_pages) {
    const Options off = parse_args({"whale_pbr", "--strata-geometry-pages"});
    CHECK(off.strata_geometry_pages);
    CHECK(!off.strata_prev_palette);

    const Options on = parse_args({"whale_pbr", "--strata-prev-palette"});
    CHECK(on.strata_prev_palette);
    CHECK(on.strata_geometry_pages);
    CHECK(on.strata_pages);
    CHECK(on.strata);
    CHECK(on.quality_overrides.strata);
}

TEST_CASE(pbr_options_transparent_page_flag_implies_geometry_pages) {
    const Options off = parse_args({"whale_pbr", "--strata-geometry-pages"});
    CHECK(!off.strata_transparent_page);

    const Options on = parse_args({"whale_pbr", "--strata-transparent-page"});
    CHECK(on.strata_transparent_page);
    CHECK(on.strata_geometry_pages);
    CHECK(on.strata_pages);
    CHECK(on.strata);
    CHECK(on.quality_overrides.strata);
}