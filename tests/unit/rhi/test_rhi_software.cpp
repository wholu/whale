// Tests for the software RHI backend - the second backend that actually
// renders. One case per invariant, from docs/design/rhi-multibackend-notes.md:
// the surface is acquired through the one dispatch point, an incomplete table
// is refused loudly, the rasterizer honours clear/depth/coverage, the readback
// round-trips, and the same draw is deterministic.
#include "whale/rhi/BackendRegistry.h"
#include "whale/rhi/SoftwareFramebuffer.h"
#include "whale/rhi/software/SoftwareBackend.h"

#include "test_framework.h"

#include <cstring>
#include <vector>

namespace {

using namespace whale;
using namespace whale::rhi;
using whale::rhi::software::Api;
using whale::rhi::software::FrameDesc;
using whale::rhi::software::ObjectHandle;
using whale::rhi::software::Vertex;

// A framebuffer guard: acquire, and always destroy through the same table.
struct Surface {
    Api api{};
    ObjectHandle object = nullptr;

    explicit Surface(const FrameDesc& desc) {
        if (!software::acquire_software_framebuffer(desc, &api, &object)) {
            return;
        }
        api.begin(object);
    }
    ~Surface() {
        if (object != nullptr && api.destroy != nullptr) {
            api.destroy(object);
        }
    }
    [[nodiscard]] bool ok() const { return object != nullptr; }
    [[nodiscard]] std::vector<u8> pixels() const {
        std::vector<u8> out(static_cast<std::size_t>(api.width(object)) *
                            api.height(object) * 4);
        api.read_pixels(object, out.data(), out.size());
        return out;
    }
};

Vec3 ndc(f32 x, f32 y, f32 z = 0.5f) { return {x, y, z}; }

} // namespace

TEST_CASE(rhi_software_backend_offers_the_surface) {
    reset_backends_for_tests();
    CHECK(backend_offers_software_surface(BackendId::Software));
    CHECK(software_backend_registered());
    const BackendEntry* entry = find_backend(BackendId::Software);
    REQUIRE(entry != nullptr);
    CHECK(std::string_view(entry->name) == "software");
    CHECK(entry->create_software_surface != nullptr);

    const BackendEntry* null_backend = find_backend(BackendId::Null);
    if (null_backend != nullptr) {
        CHECK(!backend_offers_software_surface(BackendId::Null));
    }
}

TEST_CASE(rhi_software_surface_is_acquired_through_the_dispatch_point) {
    reset_backends_for_tests();
    FrameDesc desc{};
    desc.width = 64;
    desc.height = 48;
    Surface surface(desc);
    REQUIRE(surface.ok());
    CHECK(surface.api.width(surface.object) == 64);
    CHECK(surface.api.height(surface.object) == 48);
    CHECK(surface.api.version == software::kApiVersion);
    CHECK(surface.api.begin != nullptr);
    CHECK(surface.api.clear != nullptr);
    CHECK(surface.api.draw_triangle != nullptr);
    CHECK(surface.api.read_pixels != nullptr);
    CHECK(surface.api.destroy != nullptr);
}

TEST_CASE(rhi_software_acquire_refuses_a_bad_request_loudly) {
    reset_backends_for_tests();
    Api api{};
    ObjectHandle object = nullptr;
    FrameDesc zero{};
    zero.width = 0;
    zero.height = 8;
    CHECK(!software::acquire_software_framebuffer(zero, &api, &object));
    CHECK(object == nullptr);

    FrameDesc desc{};
    desc.width = 8;
    desc.height = 8;
    Surface surface(desc);
    REQUIRE(surface.ok());
    u8 too_small[4] = {};
    CHECK(!surface.api.read_pixels(surface.object, too_small, sizeof(too_small)));
}

TEST_CASE(rhi_software_clear_fills_the_whole_target) {
    reset_backends_for_tests();
    FrameDesc desc{};
    desc.width = 16;
    desc.height = 16;
    Surface surface(desc);
    REQUIRE(surface.ok());
    surface.api.clear(surface.object, 0.25f, 0.5f, 0.75f, 1.0f);
    const std::vector<u8> pixels = surface.pixels();
    CHECK(pixels.size() == 16u * 16u * 4u);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        CHECK(pixels[i + 0] == 64);
        CHECK(pixels[i + 1] == 128);
        CHECK(pixels[i + 2] == 191);
        CHECK(pixels[i + 3] == 255);
    }
}

TEST_CASE(rhi_software_draws_a_triangle_with_coverage_and_depth) {
    reset_backends_for_tests();
    FrameDesc desc{};
    desc.width = 64;
    desc.height = 64;
    Surface surface(desc);
    REQUIRE(surface.ok());
    surface.api.clear(surface.object, 0.0f, 0.0f, 0.0f, 1.0f);

    const Vertex triangle[3] = {{ndc(0.0f, 0.8f, 0.5f), Vec4(1, 1, 1, 1)},
                                {ndc(-0.5f, -0.5f, 0.5f), Vec4(1, 1, 1, 1)},
                                {ndc(0.5f, -0.5f, 0.5f), Vec4(1, 1, 1, 1)}};
    surface.api.draw_triangle(surface.object, triangle);

    // A helper that answers a pixel as values, so every assertion reads the
    // colour target as it is right now: reading once and asserting after later
    // draws would test a stale snapshot.
    auto pixel = [&surface](u32 x, u32 y) -> Vec4 {
        const std::vector<u8> bytes = surface.pixels();
        const std::size_t index = static_cast<std::size_t>(y) * 64u * 4u +
                                  static_cast<std::size_t>(x) * 4u;
        return {static_cast<f32>(bytes[index + 0]) / 255.0f,
                static_cast<f32>(bytes[index + 1]) / 255.0f,
                static_cast<f32>(bytes[index + 2]) / 255.0f,
                static_cast<f32>(bytes[index + 3]) / 255.0f};
    };
    CHECK(pixel(32, 32).x == 1.0f);  // the centre is inside the triangle
    CHECK(pixel(1, 1).x == 0.0f);    // the corner is still the clear color

    const Vertex nearer[3] = {{ndc(0.0f, 0.8f, 0.1f), Vec4(1, 0, 0, 1)},
                              {ndc(-0.5f, -0.5f, 0.1f), Vec4(1, 0, 0, 1)},
                              {ndc(0.5f, -0.5f, 0.1f), Vec4(1, 0, 0, 1)}};
    surface.api.draw_triangle(surface.object, nearer);
    CHECK(pixel(32, 32).x == 1.0f);  // the nearer triangle wins the depth test
    CHECK(pixel(32, 32).y == 0.0f);

    const Vertex farther[3] = {{ndc(0.0f, 0.8f, 0.9f), Vec4(0, 0, 1, 1)},
                               {ndc(-0.5f, -0.5f, 0.9f), Vec4(0, 0, 1, 1)},
                               {ndc(0.5f, -0.5f, 0.9f), Vec4(0, 0, 1, 1)}};
    surface.api.draw_triangle(surface.object, farther);
    CHECK(pixel(32, 32).x == 1.0f);  // still red
    CHECK(pixel(32, 32).y == 0.0f);
    CHECK(pixel(32, 32).z == 0.0f);  // blue never lands: it is behind
}

TEST_CASE(rhi_software_a_degenerate_triangle_is_a_no_op) {
    reset_backends_for_tests();
    FrameDesc desc{};
    desc.width = 16;
    desc.height = 16;
    Surface surface(desc);
    REQUIRE(surface.ok());
    surface.api.clear(surface.object, 0.0f, 1.0f, 0.0f, 1.0f);
    const Vertex line[3] = {{ndc(-0.5f, 0.0f), Vec4(1, 1, 1, 1)},
                            {ndc(0.0f, 0.0f), Vec4(1, 1, 1, 1)},
                            {ndc(0.5f, 0.0f), Vec4(1, 1, 1, 1)}};
    surface.api.draw_triangle(surface.object, line);
    const std::vector<u8> pixels = surface.pixels();
    for (std::size_t i = 1; i < pixels.size(); i += 4) {
        CHECK(pixels[i] == 255);
    }
}

TEST_CASE(rhi_software_a_draw_is_deterministic) {
    reset_backends_for_tests();
    auto run_once = [](u32 seed) {
        FrameDesc desc{};
        desc.width = 96;
        desc.height = 96;
        Surface surface(desc);
        surface.api.clear(surface.object, 0.1f, 0.1f, 0.1f, 1.0f);
        const f32 offset = static_cast<f32>(seed % 7) * 0.03f;
        const Vertex vertices[3] = {
            {ndc(offset - 0.4f, 0.6f, 0.4f), Vec4(0.9f, 0.2f, 0.3f, 1.0f)},
            {ndc(offset, -0.6f, 0.4f), Vec4(0.2f, 0.9f, 0.3f, 1.0f)},
            {ndc(offset + 0.4f, -0.2f, 0.4f), Vec4(0.2f, 0.3f, 0.9f, 1.0f)},
        };
        surface.api.draw_triangle(surface.object, vertices);
        return surface.pixels();
    };

    const std::vector<u8> first = run_once(3);
    const std::vector<u8> second = run_once(3);
    CHECK(first == second);
    const std::vector<u8> different = run_once(1);
    CHECK(different != first);
}

TEST_CASE(rhi_software_the_backend_is_selectable_by_name) {
    reset_backends_for_tests();
    const BackendEntry* selected = select_backend(BackendId::Software, kMaxFeatureLevel);
    REQUIRE(selected != nullptr);
    CHECK(selected->id == BackendId::Software);
    CHECK(std::string_view(active_backend_name()) == "software");
    FrameDesc desc{};
    desc.width = 32;
    desc.height = 32;
    Surface surface(desc);
    CHECK(surface.ok());
}
