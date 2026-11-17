#include "flora.h"

#include "leaf_atlas.h"
#include "sun_shadows.h"

#include "whale/core/Log.h"

#include <cmath>
#include <functional>
#include <fstream>
#include <random>
#include <vector>

namespace lantern_rift {

using namespace whale;

namespace {

// One vertex of one plant. The blade is curved, so a vertex carries its position along the blade (t) as well as
// which side of the blade it is on; everything else is per-plant data repeated across its vertices.
struct FloraVertex {
    Vec3 anchor;
    f32 side;   // -1 or +1 across the blade, 0 at the tip
    f32 along;  // 0 at the root, 1 at the tip
    f32 width;
    f32 height;
    f32 kind;     // 0 hinged blade, 1 leaf card, 2 rigid wood
    f32 palette;  // 0 grass, 1 leaf, 2 bark
    f32 seed;     // per-plant randomness: colour, lean direction, wind phase
    f32 pad = 0.0f;
    Vec4 shadow;  // baked light-space shadow coordinate, same layout as the scene vertices
};

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const usize size = static_cast<usize>(file.tellg());
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(size);
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

// A blade with three segments. The extra segment is the whole difference between a strip and a leaf: the curve is
// real geometry, so the silhouette bends, the lighting varies along it, and it does not read as a flat card.
// Vertices are emitted as three triangles because the pipeline has no index buffer; a blade is 9 vertices.
// A single triangle of plant surface, positioned directly in the world. Used by the tube builder, which knows the
// exact corners of every side and cannot use the billboard path.
void push_blade_triangle(std::vector<FloraVertex>& out, const Vec3& a, const Vec3& b, const Vec3& c, f32 seed,
                         f32 palette, f32 ao);

void push_blade(std::vector<FloraVertex>& out, const Vec3& base, f32 width, f32 height, f32 seed,
                f32 kind = 0.0f, f32 palette = 0.0f, f32 tip_scale = 0.0f, f32 ao = 1.0f) {
    struct Point {
        f32 side;
        f32 along;
    };
    // t = 0, 0.5, 1: two vertices across at the root and the middle, a single vertex at the tip.
    const Point points[5] = {{-1.0f, 0.0f}, {1.0f, 0.0f}, {-1.0f, 0.5f},
                             {1.0f, 0.5f},  {tip_scale, 1.0f}};
    const int triangles[3][3] = {{0, 1, 2}, {1, 3, 2}, {2, 3, 4}};
    for (const auto& triangle : triangles) {
        for (const int index : triangle) {
            out.push_back(
                {base, points[index].side, points[index].along, width, height, kind, palette, seed, ao});
        }
    }
}

void push_blade_triangle(std::vector<FloraVertex>& out, const Vec3& a, const Vec3& b, const Vec3& c, f32 seed,
                         f32 palette, f32 ao) {
    // Width and height are zero and along is only used for shading, so the vertex stage displaces nothing: the
    // corners go to the card exactly where the tube put them. This is the one place where the billboard path has to
    // be switched off rather than fought with.
    for (const Vec3& corner : {a, b, c}) {
        out.push_back({corner, 0.0f, 0.80f, 0.0f, 0.0f, 2.0f, palette, seed, ao});
    }
}

// Any two perpendicular axes around a direction: the basis a tube is built on.
void basis_around(const Vec3& direction, Vec3& axis_u, Vec3& axis_v) {
    const Vec3 reference = std::fabs(direction.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    axis_u = normalize(cross(direction, reference));
    axis_v = cross(direction, axis_u);
}

// A tube between two points, with a taper. A trunk made of two crossed cards is a plank: from any angle other than
// edge-on it is a flat wall of colour, and it is the first thing the eye rejects on a close tree.
void push_tube(std::vector<FloraVertex>& out, const Vec3& a, const Vec3& b, f32 radius_a, f32 radius_b, f32 seed,
               f32 palette, f32 ao) {
    const Vec3 along = b - a;
    if (length_squared(along) < 1e-6f) {
        return;
    }
    Vec3 axis_u;
    Vec3 axis_v;
    basis_around(normalize(along), axis_u, axis_v);
    constexpr u32 sides = 6u;
    for (u32 side = 0; side < sides; ++side) {
        const f32 a0 = (static_cast<f32>(side) / static_cast<f32>(sides)) * 6.2831853f;
        const f32 a1 = (static_cast<f32>(side + 1u) / static_cast<f32>(sides)) * 6.2831853f;
        const Vec3 dir0 = axis_u * std::cos(a0) + axis_v * std::sin(a0);
        const Vec3 dir1 = axis_u * std::cos(a1) + axis_v * std::sin(a1);
        push_blade_triangle(out, a + dir0 * radius_a, a + dir1 * radius_a, b + dir0 * radius_b, seed, palette, ao);
        push_blade_triangle(out, a + dir1 * radius_a, b + dir1 * radius_b, b + dir0 * radius_b, seed, palette, ao);
    }
}

void push_cylinder(std::vector<FloraVertex>& out, const Vec3& base, f32 height, f32 radius_bottom,
                   f32 radius_top, f32 seed, f32 palette, f32 ao) {
    constexpr u32 sides = 9u;
    for (u32 side = 0; side < sides; ++side) {
        const f32 a0 = (static_cast<f32>(side) / static_cast<f32>(sides)) * 6.2831853f;
        const f32 a1 = (static_cast<f32>(side + 1u) / static_cast<f32>(sides)) * 6.2831853f;
        const Vec3 b0{base.x + std::cos(a0) * radius_bottom, base.y, base.z + std::sin(a0) * radius_bottom};
        const Vec3 b1{base.x + std::cos(a1) * radius_bottom, base.y, base.z + std::sin(a1) * radius_bottom};
        const Vec3 t0{base.x + std::cos(a0) * radius_top, base.y + height,
                      base.z + std::sin(a0) * radius_top};
        const Vec3 t1{base.x + std::cos(a1) * radius_top, base.y + height,
                      base.z + std::sin(a1) * radius_top};
        // Two triangles per side. The blade corridor widens across the view, but a trunk is a solid: it uses its own
        // geometry, so `side` is only used here to place the corners at 0 and 1.
        push_blade_triangle(out, b0, b1, t0, seed, palette, ao);
        push_blade_triangle(out, b1, t1, t0, seed, palette, ao);
    }
}

} // namespace

bool Flora::create(rhi::Device& device, const Level& level, const std::filesystem::path& shader_dir,
                   SunShadows* sun_shadows) {
    std::mt19937 rng(level.seed ^ 0x51ed270bu);
    std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
    std::uniform_real_distribution<f32> signed_unit(-1.0f, 1.0f);

    std::vector<FloraVertex> vertices;

    const auto inside_any_solid = [&level](const Vec3& point) {
        for (const Solid& solid : level.solids) {
            const AABB& b = solid.bounds;
            if (point.x > b.min.x && point.x < b.max.x && point.z > b.min.z && point.z < b.max.z) {
                return true;
            }
        }
        return false;
    };
    // The path: feet have worn the middle of the rift bare, so the corridor has a centre to walk down and the grass
    // has an edge. Grass everywhere reads as a texture; grass with an edge reads as a place.
    const auto on_path = [](f32 x, f32 z) {
        return std::abs(x) < 0.50f + std::abs(std::sin(z * 0.33f)) * 0.32f;
    };

    // --- ground cover: a very short, very dense layer. This is what stops bare soil from meeting knee-high blades
    // with nothing in between.
    for (u32 index = 0; index < 13000u; ++index) {
        const f32 z = level.spawn.z - unit(rng) * 62.0f;
        const f32 x = signed_unit(rng) * 6.6f;
        const Vec3 point{x, 0.0f, z};
        if (inside_any_solid(point) || on_path(x, z)) {
            continue;
        }
        push_blade(vertices, Vec3{x, ground_height(level, point) - 0.008f, z}, 0.022f + unit(rng) * 0.030f,
                   0.030f + unit(rng) * 0.055f, unit(rng), 0.0f, 0.0f, 0.2f);
        ++stats_.blades;
    }

    // --- trampled cover: short, sparse blades inside the path. A completely bare strip of soil in the middle of a
    // meadow looks swept, not walked on; what a path actually has is crushed, half-length grass.
    for (u32 index = 0; index < 3200u; ++index) {
        const f32 z = level.spawn.z - unit(rng) * 62.0f;
        const f32 x = signed_unit(rng) * 3.2f;
        const Vec3 point{x, 0.0f, z};
        if (!on_path(x, z) || inside_any_solid(point)) {
            continue;
        }
        push_blade(vertices, Vec3{x, ground_height(level, point) - 0.01f, z}, 0.020f + unit(rng) * 0.026f,
                   0.030f + unit(rng) * 0.055f, unit(rng), 0.0f, 0.0f, 0.0f);
        ++stats_.blades;
    }

    // --- grass: tufts of hinged blades. Heights are biased low (r*r) so most blades are short and a few are tall,
    // which is how a real tuft is built and why it does not read as a uniform brush.
    // Two scales, not one: tufts cluster into patches. A uniform scatter gives an even speckle that reads as noise
    // no matter how good a single blade looks; patches give the field places where it is thick and places where the
    // soil shows through, which is what grass actually does.
    std::vector<Vec3> patches;
    for (u32 patch = 0; patch < 260u; ++patch) {
        patches.push_back(Vec3{signed_unit(rng) * 6.6f, 0.0f, level.spawn.z - unit(rng) * 62.0f});
    }
    // Density is a budget: past a point every extra blade adds noise, not grass. The clumps do the covering and
    // the eye resolves them as turf; twice as many thin blades only made the ground mottled.
    const u32 tuft_count = 4200u;
    for (u32 tuft = 0; tuft < tuft_count; ++tuft) {
        const Vec3& patch = patches[tuft % patches.size()];
        const f32 angle = unit(rng) * 6.2831853f;
        const f32 radius = 0.6f + std::sqrt(unit(rng)) * 3.2f;
        const f32 z = patch.z + std::sin(angle) * radius;
        const f32 x = patch.x + std::cos(angle) * radius;
        const Vec3 point{x, 0.0f, z};
        if (inside_any_solid(point) || on_path(x, z)) {
            continue;
        }
        const f32 spread = 0.09f + unit(rng) * 0.26f;
        const f32 tuft_height = 0.10f + unit(rng) * 0.20f;
        const u32 blades = 4u + static_cast<u32>(unit(rng) * 5.0f);
        const f32 base_y = ground_height(level, point) - 0.02f;
        for (u32 blade = 0; blade < blades; ++blade) {
            const f32 angle = unit(rng) * 6.2831853f;
            const f32 radius = std::sqrt(unit(rng)) * spread;
            const f32 height = tuft_height * (0.55f + unit(rng) * unit(rng) * 1.1f);
            const f32 width = 0.018f + unit(rng) * 0.030f;
            const Vec3 base{x + std::cos(angle) * radius, base_y, z + std::sin(angle) * radius};
            push_blade(vertices, base, width, height, unit(rng), 0.0f, 0.0f, 0.0f);
            ++stats_.blades;
        }
    }

    // --- shrubs: many thin blades, a little taller, with a few leaf cards at the top so they silhouette.
    for (u32 index = 0; index < 300u; ++index) {
        const f32 z = level.spawn.z - unit(rng) * 60.0f;
        const f32 x = signed_unit(rng) * 6.4f;
        const Vec3 point{x, 0.0f, z};
        if (inside_any_solid(point)) {
            continue;
        }
        const f32 base_y = ground_height(level, point) - 0.03f;
        for (int blade = 0; blade < 14; ++blade) {
            const f32 height = 0.30f + unit(rng) * 0.42f;
            push_blade(vertices,
                       Vec3{x + signed_unit(rng) * 0.22f, base_y, z + signed_unit(rng) * 0.22f},
                       0.016f + unit(rng) * 0.022f, height, unit(rng), 0.0f, 0.0f, 0.0f);
        }
        for (int leaf = 0; leaf < 5; ++leaf) {
            const f32 card = 0.22f + unit(rng) * 0.20f;
            push_blade(vertices,
                       Vec3{x + signed_unit(rng) * 0.3f, base_y + 0.28f + unit(rng) * 0.3f,
                            z + signed_unit(rng) * 0.3f},
                       card, card * 0.8f, unit(rng), 1.0f, 1.0f, 1.0f);
        }
        ++stats_.shrubs;
    }

    // --- trees: a rigid trunk, short branches that hide inside the crown, and a crown of leaf cards laid on a
    // dome. A crown that is cards pinned on branch ends reads as a lump on a stick: the cards have to fill a volume
    // - denser towards the inside, arcing outwards - with each card angled to the dome so the whole thing catches
    // the light like one surface. The AO falls with depth so the inside of the crown is in its own shadow.
    for (u32 index = 0; index < 18u; ++index) {
        const f32 z = level.spawn.z - 6.0f - unit(rng) * 52.0f;
        const f32 x = (unit(rng) < 0.5f ? -1.0f : 1.0f) * (4.4f + unit(rng) * 2.4f);
        const Vec3 point{x, 0.0f, z};
        if (inside_any_solid(point)) {
            continue;
        }
        const f32 base_y = ground_height(level, point);
        const f32 trunk_height = 2.2f + unit(rng) * 2.2f;
        const f32 trunk_width = 0.34f + unit(rng) * 0.18f;
        const f32 leaf_size = trunk_height * (0.13f + unit(rng) * 0.06f);
        const f32 trunk_seed = unit(rng);
        push_cylinder(vertices, Vec3{x, base_y - 0.05f, z}, trunk_height, trunk_width * 0.52f,
                      trunk_width * 0.24f, trunk_seed, 2.0f, 0.85f);

        // The skeleton first, the leaves on it second. A crown hung on a rigid dome is an umbrella; what makes a tree
        // is that a branch forks, the fork forks again, and the leaves sit at the ends of the last of them.
        struct Wood {
            Vec3 a;
            Vec3 b;
            f32 radius_a;
            f32 radius_b;
            f32 ao;
        };
        struct LeafSite {
            Vec3 position;
            f32 size;
        };
        std::vector<Wood> wood;
        std::vector<LeafSite> sites;

        // Recursive growth. `depth` 0 is the trunk, 3 is a twig; each level is shorter, thinner and more erratic, and
        // the deviation is applied to the heading rather than to the tip, so a branch bends instead of jumping.
        const std::function<void(const Vec3&, const Vec3&, f32, f32, u32)> grow =
            [&](const Vec3& start, const Vec3& direction, f32 length, f32 radius, u32 depth) {
                const u32 steps = std::max(3u, static_cast<u32>(length / 0.62f));
                Vec3 point = start;
                Vec3 heading = direction;
                for (u32 step = 0; step < steps; ++step) {
                    const f32 wander = depth == 0 ? 0.12f : 0.28f;
                    heading.x += signed_unit(rng) * wander;
                    heading.z += signed_unit(rng) * wander;
                    heading.y += signed_unit(rng) * wander * 0.4f;
                    heading = normalize(heading);
                    const Vec3 next = point + heading * (length / static_cast<f32>(steps));
                    wood.push_back({point, next, radius, radius * 0.94f, 1.0f});
                    point = next;

                    if (depth < 3u && static_cast<f32>(step) > static_cast<f32>(steps) * 0.45f && unit(rng) < 0.7f) {
                        Vec3 axis_u;
                        Vec3 axis_v;
                        basis_around(heading, axis_u, axis_v);
                        const f32 swing = unit(rng) * 6.2831853f;
                        const f32 spread = depth == 0 ? 0.55f : 0.75f;
                        Vec3 child =
                            normalize(heading + (axis_u * std::cos(swing) + axis_v * std::sin(swing)) * spread);
                        child.y = std::max(child.y, 0.05f);
                        grow(point, child, length * (depth == 0 ? 0.72f : 0.62f), radius * 0.66f, depth + 1u);
                    }

                    const bool tip =
                        depth >= 2u || (depth == 1u && static_cast<f32>(step) > static_cast<f32>(steps) * 0.7f);
                    if (tip) {
                        const u32 leaves = 3u + static_cast<u32>(unit(rng) * 3.0f);
                        for (u32 leaf = 0; leaf < leaves; ++leaf) {
                            Vec3 axis_u;
                            Vec3 axis_v;
                            basis_around(heading, axis_u, axis_v);
                            const f32 swing = unit(rng) * 6.2831853f;
                            const Vec3 offset =
                                (axis_u * std::cos(swing) + axis_v * std::sin(swing)) * (unit(rng) * 0.45f);
                            sites.push_back({point + offset + Vec3{0.0f, unit(rng) * 0.22f, 0.0f},
                                             leaf_size * (0.75f + unit(rng) * 0.55f)});
                        }
                    }
                }
            };

        grow(Vec3{x, base_y - 0.08f, z}, Vec3{signed_unit(rng) * 0.16f, 1.0f, signed_unit(rng) * 0.16f},
             trunk_height, trunk_width * 0.30f, 0u);

        // Crown statistics for the occlusion term: where the leaves actually ended up, and how far they reach.
        Vec3 centre{};
        for (const LeafSite& site : sites) {
            centre = centre + site.position;
        }
        if (!sites.empty()) {
            centre = centre * (1.0f / static_cast<f32>(sites.size()));
        }
        f32 extent = 0.5f;
        for (const LeafSite& site : sites) {
            extent = std::max(extent, length(site.position - centre));
        }

        for (const Wood& piece : wood) {
            // Wood darkens towards the inside of the crown: that is the cue that a branch is behind leaves rather
            // than in front of them.
            const f32 depth_ratio = std::min(1.0f, length(piece.a - centre) / (extent + 0.001f));
            push_tube(vertices, piece.a, piece.b, piece.radius_a, piece.radius_b, trunk_seed + 0.11f, 2.0f,
                      0.45f + 0.55f * depth_ratio);
        }
        for (const LeafSite& site : sites) {
            const f32 depth_ratio = std::min(1.0f, length(site.position - centre) / (extent + 0.001f));
            // Leaves at the rim see the sun; leaves in the heart of the crown are in shade they made themselves.
            push_blade(vertices, site.position, site.size, site.size, unit(rng), 1.0f, 1.0f, 1.0f,
                       0.30f + 0.70f * depth_ratio);
        }
        ++stats_.branches;
    }

    if (vertices.empty()) {
        WHALE_LOG_WARN("flora", "no vegetation was placed; the rift will be bare");
        return false;
    }
    // The shadow coordinate comes from the plant root, not from each bent vertex: a blade must not drag its own
    // shadow across the ground every gust.
    const Mat4 light = SunShadows::light_view_projection();
    for (FloraVertex& vertex : vertices) {
        vertex.shadow = shadow_coordinate(light, vertex.anchor);
    }
    vertex_count_ = static_cast<u32>(vertices.size());

    vertex_buffer_ = device.create_buffer(vertices.data(),
                                          static_cast<u32>(vertices.size() * sizeof(FloraVertex)),
                                          rhi::BufferUsage::Vertex);
    if (!vertex_buffer_) {
        WHALE_LOG_ERROR("flora", "failed to create the vegetation buffer");
        return false;
    }

    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "flora.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "flora.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("flora", "flora shaders missing in {}", shader_dir.string());
        return false;
    }

    static const rhi::VertexAttribute attributes[] = {
        {0, 0u, rhi::VertexFormat::Float3},
        {1, 12u, rhi::VertexFormat::Float2},
        {2, 20u, rhi::VertexFormat::Float2},
        {3, 28u, rhi::VertexFormat::Float4},
        {4, 44u, rhi::VertexFormat::Float4},
    };
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.attributes = attributes;
    desc.vertex_stride = sizeof(FloraVertex);
    desc.depth_test = true;
    desc.depth_write = true;
    desc.cull_back_faces = false;  // a blade has two faces and no inside
    desc.push_constant_size = sizeof(FloraPush);
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;

    // The leaf atlas: four cells of drawn leaves, uploaded once. A leaf card is only as convincing as the texture on
    // it - procedurally cutting a few ellipses per card gives blobs, not foliage.
    const u32 atlas_size = 512u;
    const std::vector<u8> leaf_pixels = make_leaf_atlas(atlas_size);
    rhi::TextureDesc atlas_desc;
    atlas_desc.width = atlas_size;
    atlas_desc.height = atlas_size;
    atlas_desc.format = rhi::TextureFormat::Rgba8Unorm;
    // TransferDst is required: an upload is a copy into the image, and the RHI refuses one without it.
    atlas_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    atlas_desc.name = "leaf_atlas";
    leaf_atlas_ = device.create_texture(atlas_desc);
    if (!leaf_atlas_ || !device.upload_texture(*leaf_atlas_, leaf_pixels.data(), leaf_pixels.size())) {
        WHALE_LOG_WARN("flora", "leaf atlas upload failed; foliage will be drawn solid");
        leaf_atlas_.reset();
    }
    rhi::SamplerDesc leaf_sampler_desc;
    leaf_sampler_desc.linear = true;
    leaf_sampler_desc.repeat = false;
    leaf_sampler_ = device.create_sampler(leaf_sampler_desc);

    if (sun_shadows != nullptr && leaf_atlas_ && leaf_sampler_) {
        static const rhi::DescriptorBinding bindings[] = {
            {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
            {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        };
        surface_layout_ = device.create_descriptor_set_layout(bindings);
        if (surface_layout_) {
            surface_set_ = device.create_descriptor_set(*surface_layout_);
            surface_set_->write_combined_image_sampler(0, sun_shadows->texture(), sun_shadows->sampler());
            surface_set_->write_combined_image_sampler(1, *leaf_atlas_, *leaf_sampler_);
            const rhi::DescriptorSetLayout* layout_ptr = surface_layout_.get();
            desc.descriptor_layouts = std::span<const rhi::DescriptorSetLayout*>(&layout_ptr, 1u);
        }
    }
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("flora", "failed to create the vegetation pipeline");
        return false;
    }
    WHALE_LOG_INFO("flora", "{} blades, {} shrubs, {} dead trees, {} vertices", stats_.blades, stats_.shrubs,
                 stats_.branches, vertex_count_);
    return true;
}

void Flora::draw(rhi::CommandList& commands, const FloraPush& push) {
    commands.bind_pipeline(*pipeline_);
    if (surface_set_) {
        commands.bind_descriptor_set(0u, *surface_set_);
    }
    commands.bind_vertex_buffer(*vertex_buffer_);
    commands.push_constants(&push, sizeof(push));
    commands.draw(vertex_count_);
}

} // namespace lantern_rift
