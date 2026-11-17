#include "whale/particles/ParticleBudget.h"
#include "whale/particles/ParticleRender.h"
#include "whale/particles/ParticleSystem.h"
#include "test_framework.h"
#include "unit/particles/particle_test_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::particles;

namespace {

std::string environment_value(const char* name) {
#if defined(_WIN32)
    char* buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) {
        return {};
    }
    std::string value(buffer);
    std::free(buffer);
    return value;
#else
    const char* value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string{value};
#endif
}

[[nodiscard]] u32 crc32_update(u32 crc, const u8* data, usize size) {
    static const std::array<u32, 256> table = [] {
        std::array<u32, 256> values{};
        for (u32 index = 0; index < 256u; ++index) {
            u32 value = index;
            for (u32 bit = 0; bit < 8u; ++bit) {
                value = (value & 1u) != 0u ? 0xEDB88320u ^ (value >> 1u) : value >> 1u;
            }
            values[index] = value;
        }
        return values;
    }();
    for (usize index = 0; index < size; ++index) {
        crc = table[(crc ^ data[index]) & 0xFFu] ^ (crc >> 8u);
    }
    return crc;
}

[[nodiscard]] u32 adler32(const std::vector<u8>& data) {
    u32 a = 1;
    u32 b = 0;
    for (const u8 value : data) {
        a = (a + value) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16u) | a;
}

void write_be32(std::ofstream& out, u32 value) {
    const char bytes[4] = {static_cast<char>(value >> 24u), static_cast<char>(value >> 16u),
                           static_cast<char>(value >> 8u), static_cast<char>(value)};
    out.write(bytes, 4);
}

void write_png_chunk(std::ofstream& out, const char* type, const std::vector<u8>& data) {
    write_be32(out, static_cast<u32>(data.size()));
    out.write(type, 4);
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
    u32 crc = 0xFFFFFFFFu;
    crc = crc32_update(crc, reinterpret_cast<const u8*>(type), 4);
    if (!data.empty()) {
        crc = crc32_update(crc, data.data(), data.size());
    }
    write_be32(out, crc ^ 0xFFFFFFFFu);
}

bool write_png(const char* path, u32 width, u32 height, const std::vector<u8>& rgb) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        return false;
    }
    static constexpr u8 kSignature[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    out.write(reinterpret_cast<const char*>(kSignature), 8);

    std::vector<u8> header;
    header.reserve(13u);
    const auto push_be32 = [&header](u32 value) {
        header.push_back(static_cast<u8>(value >> 24u));
        header.push_back(static_cast<u8>(value >> 16u));
        header.push_back(static_cast<u8>(value >> 8u));
        header.push_back(static_cast<u8>(value));
    };
    push_be32(width);
    push_be32(height);
    header.push_back(8u); // bit depth
    header.push_back(2u); // truecolour RGB
    header.push_back(0u); // compression
    header.push_back(0u); // filter
    header.push_back(0u); // interlace
    write_png_chunk(out, "IHDR", header);

    std::vector<u8> raw;
    raw.reserve(static_cast<usize>(height) * (1u + static_cast<usize>(width) * 3u));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0u); // no per-row filter
        const usize row = static_cast<usize>(y) * static_cast<usize>(width) * 3u;
        raw.insert(raw.end(), rgb.begin() + static_cast<std::ptrdiff_t>(row),
                   rgb.begin() + static_cast<std::ptrdiff_t>(row + static_cast<usize>(width) * 3u));
    }

    std::vector<u8> compressed;
    compressed.reserve(raw.size() + raw.size() / 65535u * 5u + 16u);
    compressed.push_back(0x78u); // zlib: deflate, 32K window
    compressed.push_back(0x01u); // no preset dictionary, fastest
    usize offset = 0;
    while (offset < raw.size()) {
        const usize block = std::min<usize>(65535u, raw.size() - offset);
        const bool final = offset + block == raw.size();
        compressed.push_back(final ? 1u : 0u);
        compressed.push_back(static_cast<u8>(block));
        compressed.push_back(static_cast<u8>(block >> 8u));
        const u16 inverse = static_cast<u16>(~static_cast<u16>(block));
        compressed.push_back(static_cast<u8>(inverse));
        compressed.push_back(static_cast<u8>(inverse >> 8u));
        compressed.insert(compressed.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
                          raw.begin() + static_cast<std::ptrdiff_t>(offset + block));
        offset += block;
    }
    const u32 adler = adler32(raw);
    compressed.push_back(static_cast<u8>(adler >> 24u));
    compressed.push_back(static_cast<u8>(adler >> 16u));
    compressed.push_back(static_cast<u8>(adler >> 8u));
    compressed.push_back(static_cast<u8>(adler));
    write_png_chunk(out, "IDAT", compressed);
    write_png_chunk(out, "IEND", {});
    return true;
}

struct ScreenPoint {
    f32 x = 0.0f;
    f32 y = 0.0f;
};

[[nodiscard]] bool project_point(const Mat4& view_projection, const Vec3& position, f32 width,
                                 f32 height, ScreenPoint& point) {
    const Vec4 clip = view_projection * Vec4{position, 1.0f};
    if (clip.w <= 1.0e-5f) {
        return false;
    }
    const f32 ndc_x = clip.x / clip.w;
    const f32 ndc_y = clip.y / clip.w;
    point.x = (ndc_x * 0.5f + 0.5f) * width;
    point.y = (1.0f - (ndc_y * 0.5f + 0.5f)) * height;
    return true;
}

[[nodiscard]] f32 edge(f32 ax, f32 ay, f32 bx, f32 by, f32 px, f32 py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

void fill_triangle(std::vector<u8>& rgb, u32 width, u32 height, const ScreenPoint& a,
                   const ScreenPoint& b, const ScreenPoint& c, const Vec4& color) {
    const f32 area = edge(a.x, a.y, b.x, b.y, c.x, c.y);
    if (std::fabs(area) <= 1.0e-6f) {
        return;
    }
    const f32 min_x = std::max(0.0f, std::floor(std::min({a.x, b.x, c.x})));
    const f32 max_x = std::min(static_cast<f32>(width - 1u), std::ceil(std::max({a.x, b.x, c.x})));
    const f32 min_y = std::max(0.0f, std::floor(std::min({a.y, b.y, c.y})));
    const f32 max_y = std::min(static_cast<f32>(height - 1u), std::ceil(std::max({a.y, b.y, c.y})));
    if (max_x < min_x || max_y < min_y) {
        return;
    }
    const f32 alpha = clamp(color.w, 0.0f, 1.0f);
    if (alpha <= 0.0f) {
        return;
    }
    const f32 source[3] = {clamp(color.x, 0.0f, 1.0f), clamp(color.y, 0.0f, 1.0f),
                           clamp(color.z, 0.0f, 1.0f)};
    const bool positive = area > 0.0f;
    for (u32 y = static_cast<u32>(min_y); y <= static_cast<u32>(max_y); ++y) {
        for (u32 x = static_cast<u32>(min_x); x <= static_cast<u32>(max_x); ++x) {
            const f32 px = static_cast<f32>(x) + 0.5f;
            const f32 py = static_cast<f32>(y) + 0.5f;
            const f32 w0 = edge(b.x, b.y, c.x, c.y, px, py);
            const f32 w1 = edge(c.x, c.y, a.x, a.y, px, py);
            const f32 w2 = edge(a.x, a.y, b.x, b.y, px, py);
            if ((positive && (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)) ||
                (!positive && (w0 > 0.0f || w1 > 0.0f || w2 > 0.0f))) {
                continue;
            }
            u8* pixel = rgb.data() + (static_cast<usize>(y) * width + x) * 3u;
            for (u32 channel = 0; channel < 3u; ++channel) {
                const f32 destination = static_cast<f32>(pixel[channel]) / 255.0f;
                const f32 blended = source[channel] * alpha + destination * (1.0f - alpha);
                pixel[channel] = static_cast<u8>(clamp(blended, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }
}

void write_preview_png(const ParticleRenderPacket& packet, const Mat4& view_projection,
                       const char* path) {
    constexpr u32 kWidth = 960u;
    constexpr u32 kHeight = 540u;
    std::vector<u8> rgb(static_cast<usize>(kWidth) * kHeight * 3u, 0u);
    for (u32 y = 0; y < kHeight; ++y) {
        const f32 t = static_cast<f32>(y) / static_cast<f32>(kHeight - 1u);
        const u8 red = static_cast<u8>(8.0f + 12.0f * t);
        const u8 green = static_cast<u8>(12.0f + 16.0f * t);
        const u8 blue = static_cast<u8>(28.0f + 24.0f * t);
        for (u32 x = 0; x < kWidth; ++x) {
            u8* pixel = rgb.data() + (static_cast<usize>(y) * kWidth + x) * 3u;
            pixel[0] = red;
            pixel[1] = green;
            pixel[2] = blue;
        }
    }

    for (usize index = 0; index + 5u < packet.billboard_vertices.size(); index += 6u) {
        const u32 corners[4] = {0u, 1u, 2u, 5u};
        ScreenPoint points[4];
        bool visible = true;
        for (usize corner = 0; corner < 4u; ++corner) {
            if (!project_point(view_projection,
                               packet.billboard_vertices[index + corners[corner]].position,
                               static_cast<f32>(kWidth), static_cast<f32>(kHeight),
                               points[corner])) {
                visible = false;
                break;
            }
        }
        if (!visible) {
            continue;
        }
        const Vec4 color = packet.billboard_vertices[index].color;
        fill_triangle(rgb, kWidth, kHeight, points[0], points[1], points[2], color);
        fill_triangle(rgb, kWidth, kHeight, points[0], points[2], points[3], color);
    }

    if (write_png(path, kWidth, kHeight, rgb)) {
        std::printf("    wrote particle preview to %s\n", path);
    } else {
        std::printf("    failed to write particle preview %s\n", path);
    }
}

} // namespace

TEST_CASE(particle_budget_deterministic_allocation) {
    ParticleBudget budget(ParticleBudgetLimits{5u, 0u});
    const std::vector<ParticleBudgetRequest> requests = {
        ParticleBudgetRequest{3u, 0u, 0u, 0u},
        ParticleBudgetRequest{4u, 0u, 0u, 0u},
    };
    const std::vector<u32> allocation = budget.allocate(requests);
    REQUIRE(allocation.size() == 2u);
    CHECK(allocation[0] == 3u);
    CHECK(allocation[1] == 2u);
    CHECK(budget.allocate(requests) == allocation);

    ParticleBudget empty_budget(ParticleBudgetLimits{0u, 0u});
    const std::vector<u32> none = empty_budget.allocate(requests);
    CHECK(none[0] == 0u);
    CHECK(none[1] == 0u);

    const std::vector<u32> empty = budget.allocate(std::span<const ParticleBudgetRequest>{});
    CHECK(empty.empty());
}

TEST_CASE(particle_budget_priority_and_floors) {
    ParticleBudget budget(ParticleBudgetLimits{5u, 0u});
    const std::vector<ParticleBudgetRequest> priority = {
        ParticleBudgetRequest{5u, 0u, 0u, 0u},
        ParticleBudgetRequest{5u, 0u, 10u, 0u},
    };
    const std::vector<u32> allocation = budget.allocate(priority);
    CHECK(allocation[0] == 0u);
    CHECK(allocation[1] == 5u);

    const std::vector<ParticleBudgetRequest> floors = {
        ParticleBudgetRequest{5u, 0u, 10u, 0u},
        ParticleBudgetRequest{5u, 3u, 0u, 0u},
    };
    const std::vector<u32> floored = budget.allocate(floors);
    CHECK(floored[0] == 2u);
    CHECK(floored[1] == 3u);
}

TEST_CASE(particle_budget_per_emitter_cap) {
    ParticleBudget budget(ParticleBudgetLimits{100u, 4u});
    const std::vector<ParticleBudgetRequest> requests = {
        ParticleBudgetRequest{10u, 0u, 0u, 0u},
        ParticleBudgetRequest{10u, 0u, 0u, 2u},
    };
    const std::vector<u32> allocation = budget.allocate(requests);
    CHECK(allocation[0] == 4u);
    CHECK(allocation[1] == 2u);

    const std::vector<ParticleBudgetRequest> no_cap = {
        ParticleBudgetRequest{10u, 0u, 0u, 6u},
    };
    const std::vector<u32> uncapped = budget.allocate(no_cap);
    CHECK(uncapped[0] == 4u); // the global cap still applies
}

TEST_CASE(particle_budget_ten_thousand_cpu_frame) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.emission_rate = ScalarRange{10000.0f, 10000.0f};
    asset.lifetime = ScalarRange{10.0f, 10.0f};
    asset.initial_size = ScalarRange{0.25f, 0.5f};
    asset.initial_speed = ScalarRange{0.0f, 2.0f};
    asset.shape = EmissionShape::Box;
    asset.shape_extents = Vec3{5.0f, 2.0f, 5.0f};
    asset.cull_distance = 0.0f;
    asset.max_particles = 10000u;
    asset.color_over_life.keys() = {
        {0.0f, Vec4{1.0f, 0.85f, 0.35f, 1.0f}},
        {0.5f, Vec4{1.0f, 0.35f, 0.15f, 0.8f}},
        {1.0f, Vec4{0.2f, 0.35f, 1.0f, 0.0f}},
    };

    ParticleSystem first(asset, 2024u);
    ParticleSystem second(asset, 2024u);
    std::vector<f32> frame_ms;
    frame_ms.reserve(180u);

    const auto start = std::chrono::steady_clock::now();
    for (u32 frame = 0; frame < 180u; ++frame) {
        const auto frame_start = std::chrono::steady_clock::now();
        first.step(1.0f / 60.0f);
        const auto frame_end = std::chrono::steady_clock::now();
        frame_ms.push_back(
            std::chrono::duration<f32, std::milli>(frame_end - frame_start).count());
        second.step(1.0f / 60.0f);
    }
    const auto end = std::chrono::steady_clock::now();
    const f32 total_ms = std::chrono::duration<f32, std::milli>(end - start).count();

    CHECK(first.active_count() <= 10000u);
    CHECK(first.active_count() >= 9900u);
    CHECK(first.particles() == second.particles());
    CHECK(particle_test::hash_particles(first.particles()) ==
          particle_test::hash_particles(second.particles()));

    std::vector<f32> sorted_ms = frame_ms;
    std::sort(sorted_ms.begin(), sorted_ms.end());
    const f32 p50 = sorted_ms[sorted_ms.size() / 2u];
    const f32 p95 = sorted_ms[(sorted_ms.size() * 95u) / 100u];
    if (test::perf_gate("particle_budget_ten_thousand_cpu_frame")) {
        std::printf("    10k CPU particles: %zu active, p50 %.3f ms, p95 %.3f ms, total %.1f ms\n",
                    static_cast<std::size_t>(first.active_count()), static_cast<double>(p50),
                    static_cast<double>(p95), static_cast<double>(total_ms));
        // Generous ceiling: this is a correctness test, not the M28 performance
        // gate. Debug builds on CI are much slower than the UHD target.
        CHECK(total_ms < 5000.0f);
    }

    ParticleRenderContext context;
    context.view = Mat4::look_at_rh(Vec3{0.0f, 5.0f, 20.0f}, Vec3::zero(), Vec3::unit_y());
    context.view_projection = Mat4::perspective_rh_zo(radians(50.0f), 16.0f / 9.0f, 0.1f, 200.0f) *
                              context.view;
    context.camera_position = Vec3{0.0f, 5.0f, 20.0f};
    context.cull_by_distance = false;

    ParticleRenderPacket packet;
    const auto render_start = std::chrono::steady_clock::now();
    build_particle_render_data(first.particles(), first.asset(), context, packet);
    const auto render_end = std::chrono::steady_clock::now();
    const f32 render_ms = std::chrono::duration<f32, std::milli>(render_end - render_start).count();
    std::printf("    10k render packet: %zu vertices, %zu batches, %.3f ms\n",
                packet.billboard_vertices.size(), packet.batches.size(),
                static_cast<double>(render_ms));

    CHECK(packet.billboard_vertices.size() == static_cast<usize>(first.active_count()) * 6u);
    CHECK(packet.batches.size() == 1u);
    CHECK(packet.budget_dropped == 0u);

    context.budget = 5000u;
    ParticleRenderPacket budgeted;
    build_particle_render_data(first.particles(), first.asset(), context, budgeted);
    CHECK(budgeted.billboard_vertices.size() == 30000u);
    CHECK(budgeted.budget_dropped == first.active_count() - 5000u);

    const std::string preview = environment_value("WHALE_PARTICLE_PREVIEW");
    if (!preview.empty()) {
        // A separate, livelier emitter makes a readable diagnostic image: a
        // short-lived fountain instead of the dense static box used above.
        EmitterAsset preview_asset = particle_test::point_emitter();
        preview_asset.emission_rate = ScalarRange{1400.0f, 1400.0f};
        preview_asset.lifetime = ScalarRange{1.4f, 3.0f};
        preview_asset.initial_speed = ScalarRange{2.5f, 6.0f};
        preview_asset.initial_size = ScalarRange{0.09f, 0.22f};
        preview_asset.gravity = Vec3{0.0f, -9.81f, 0.0f};
        preview_asset.drag = 0.15f;
        preview_asset.shape = EmissionShape::Cone;
        preview_asset.cone_angle_deg = 38.0f;
        preview_asset.spread_deg = 12.0f;
        preview_asset.direction = Vec3::unit_y();
        preview_asset.max_particles = 4000u;
        preview_asset.cull_distance = 0.0f;
        preview_asset.size_over_life.keys() = {{0.0f, 0.25f, 0.0f, 0.4f},
                                               {0.35f, 1.0f, 0.0f, 0.0f},
                                               {1.0f, 0.35f, 0.0f, 0.0f}};
        preview_asset.color_over_life.keys() = {
            {0.0f, Vec4{1.0f, 0.95f, 0.55f, 1.0f}},
            {0.35f, Vec4{1.0f, 0.55f, 0.15f, 0.9f}},
            {0.75f, Vec4{0.85f, 0.15f, 0.05f, 0.55f}},
            {1.0f, Vec4{0.15f, 0.1f, 0.35f, 0.0f}},
        };

        ParticleSystem preview_system(preview_asset, 777u);
        for (u32 frame = 0; frame < 240u; ++frame) {
            preview_system.step(1.0f / 60.0f);
        }

        ParticleRenderContext preview_context;
        preview_context.view =
            Mat4::look_at_rh(Vec3{0.0f, 4.5f, 10.5f}, Vec3{0.0f, 2.0f, 0.0f}, Vec3::unit_y());
        preview_context.view_projection =
            Mat4::perspective_rh_zo(radians(50.0f), 16.0f / 9.0f, 0.1f, 200.0f) *
            preview_context.view;
        preview_context.camera_position = Vec3{0.0f, 4.5f, 10.5f};
        preview_context.cull_by_distance = false;

        ParticleRenderPacket preview_packet;
        build_particle_render_data(preview_system.particles(), preview_system.asset(),
                                   preview_context, preview_packet);
        write_preview_png(preview_packet, preview_context.view_projection, preview.c_str());
    }
}
