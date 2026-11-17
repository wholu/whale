#pragma once

// The strata HZB tests' shared helpers, moved out of test_strata_hzb.cpp by the module-layout
// split lane. Every unit includes this header, so a helper is defined once and no unit carries
// a copy it does not call.
//
// The definitions are byte-identical to the ones they came from, modulo the `inline` the
// header adds (proved by build/verify_hzb_split.py); nothing else changed.

#include "strata/StrataCuller.h"
#include "strata/StrataHzb.h"
#include "strata/StrataHzbPass.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace whale;


constexpr u32 kWidth = 16;
constexpr u32 kHeight = 16;

inline std::vector<f32> flat_depth(f32 value) {
    return std::vector<f32>(static_cast<usize>(kWidth) * kHeight, value);
}

inline std::vector<u8> read_effect_spirv(const char* filename) {
    const std::filesystem::path path =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename;
#else
        std::filesystem::path("shaders") / filename;
#endif
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::printf("    missing shader: %s\n", path.string().c_str());
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

inline asset::StrataAsset make_two_cluster_asset() {    asset::StrataAsset strata;
    for (u32 index = 0; index < 2u; ++index) {
        asset::StrataCluster cluster;
        cluster.index_count = 3u;
        cluster.first_index = index * 3u;
        cluster.center = {0.0f, 0.0f, index == 0u ? 0.8f : 0.3f};
        cluster.radius = 0.25f;
        cluster.bounds_min = {-0.25f, -0.25f, cluster.center[2] - 0.05f};
        cluster.bounds_max = {0.25f, 0.25f, cluster.center[2] + 0.05f};
        cluster.parent = asset::kStrataNoParent;
        strata.clusters.push_back(cluster);
    }
    return strata;
}

inline asset::StrataCut make_cut() {
    asset::StrataCut cut;
    cut.clusters = {0u, 1u};
    cut.triangle_count = 2u;
    cut.max_error_px = 0.0f;
    return cut;
}

inline asset::StrataView make_identity_view() {
    asset::StrataView view;
    view.view_projection = Mat4::identity();
    view.eye = {0.0f, 0.0f, -1.0f};
    view.forward = {0.0f, 0.0f, 1.0f};
    view.viewport_height = static_cast<f32>(kHeight);
    view.tan_half_fov_y = 0.57735026f;
    view.near_plane = 0.1f;
    view.error_px = 1000.0f;
    return view;
}

constexpr u32 kRepairExtent = 64;

// Three leaf clusters at z = 0.8. A is in the left quarter, C in the far-left quarter and B in
// the right quarter. A moving wall covers the left of the screen; the depth image below moves
// its right edge, so A becomes visible while C stays covered.
inline asset::StrataAsset make_repair_asset() {
    asset::StrataAsset strata;
    const f32 xs[3] = {-0.4f, -0.8f, 0.4f};
    for (const f32 x : xs) {
        asset::StrataCluster cluster;
        cluster.index_count = 3u;
        cluster.first_index = 0u;
        cluster.center = {x, 0.0f, 0.8f};
        cluster.radius = 0.06f;
        cluster.bounds_min = {x - 0.05f, -0.05f, 0.79f};
        cluster.bounds_max = {x + 0.05f, 0.05f, 0.81f};
        cluster.parent = asset::kStrataNoParent;
        strata.clusters.push_back(cluster);
    }
    return strata;
}

inline asset::StrataView make_repair_view() {
    asset::StrataView view;
    view.view_projection = Mat4::identity();
    view.eye = {0.0f, 0.0f, 0.0f};
    view.forward = {0.0f, 0.0f, 1.0f};
    view.viewport_height = static_cast<f32>(kRepairExtent);
    view.tan_half_fov_y = 0.57735026f;
    view.near_plane = 0.1f;
    view.error_px = 1.0e6f; // Every leaf is selected; only the HZB decides.
    return view;
}

// Opaque wall of depth 0.5 covering pixel columns [0, wall_pixels); the rest is empty (1.0).
inline std::vector<f32> wall_depth(u32 wall_pixels, u32 extent = kRepairExtent) {
    std::vector<f32> depth(static_cast<usize>(extent) * extent, 1.0f);
    for (u32 y = 0; y < extent; ++y) {
        for (u32 x = 0; x < wall_pixels; ++x) {
            depth[static_cast<usize>(y) * extent + x] = 0.5f;
        }
    }
    return depth;
}

inline std::vector<f32> flat_depth_for_extent(f32 value, u32 extent = kRepairExtent) {
    return std::vector<f32>(static_cast<usize>(extent) * extent, value);
}

inline asset::StrataCut make_repair_cut() {
    asset::StrataCut cut;
    cut.clusters = {0u, 1u, 2u};
    cut.triangle_count = 3u;
    return cut;
}

inline bool contains(const std::vector<u32>& list, u32 value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}


