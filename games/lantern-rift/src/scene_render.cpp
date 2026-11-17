#include "scene_render.h"

#include "sun_shadows.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cmath>
#include <fstream>
#include <random>
#include <vector>

namespace lantern_rift {

using namespace whale;

namespace {

struct Vertex {
    Vec3 position;
    Vec3 normal;
    Vec3 color;
    // Material id: 0 ground, 1 masonry. It has to be an attribute and not a function of the normal - deciding
    // "floor or wall" from normal.y painted brick onto every slope of the terrain, which is exactly the large
    // sharp-edged dark patches that kept appearing on the ground.
    f32 kind;
    f32 pad;
    // Light-space shadow coordinate, baked once on the CPU: the sun and the geometry are both static, so the
    // fragment shader needs no matrix to find its place in the shadow map.
    Vec4 shadow;
};

// A stone as an octahedron with jittered vertices: eight triangles and a silhouette that is not a box. Boxes were
// what made the foreground read as "slabs sitting on the ground" - every edge parallel, every face the same size, and
// the eye recognises it instantly. Jitter is seeded per stone so it is stable across frames.
void push_pebble(std::vector<Vertex>& out, const Vec3& centre, const Vec3& half, f32 seed, const Vec3& color) {
    const auto jitter = [seed](u32 index) {
        const f32 base = std::sin(seed * 12.9898f + static_cast<f32>(index) * 78.233f) * 43758.5453f;
        return (base - std::floor(base)) - 0.5f;
    };
    Vec3 corners[6];
    const Vec3 axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (u32 index = 0; index < 6u; ++index) {
        const f32 wobble = 0.72f + 0.55f * (jitter(index) + 0.5f);
        corners[index] = centre + Vec3{axes[index].x * half.x * wobble, axes[index].y * half.y * wobble,
                                       axes[index].z * half.z * wobble};
        if (index >= 2u) {
            corners[index].x += jitter(index + 8u) * half.x * 0.45f;
            corners[index].z += jitter(index + 16u) * half.z * 0.45f;
        }
    }
    const int faces[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4},
                             {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
    for (const auto& face : faces) {
        const Vec3& a = corners[face[0]];
        const Vec3& b = corners[face[1]];
        const Vec3& c = corners[face[2]];
        Vec3 normal = normalize(cross(b - a, c - a));
        // Point the face away from the stone centre: an inward normal shades black, which is what turned the
        // stones into dark patches twice already.
        const Vec3 to_face = (a + b + c) * (1.0f / 3.0f) - centre;
        if (dot(normal, to_face) < 0.0f) {
            normal = Vec3{-normal.x, -normal.y, -normal.z};
        }
        out.push_back({a, normal, color, 0.0f, 0.0f, Vec4{}});
        out.push_back({b, normal, color, 0.0f, 0.0f, Vec4{}});
        out.push_back({c, normal, color, 0.0f, 0.0f, Vec4{}});
    }
}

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

void push_box(std::vector<Vertex>& out, const AABB& bounds, const Vec3& color, f32 kind = 1.0f) {
    const Vec3 c = (bounds.min + bounds.max) * 0.5f;
    const Vec3 e = (bounds.max - bounds.min) * 0.5f;
    // Six faces, two triangles each, outward normals. A box is the cheapest solid a ruin can have.
    const Vec3 faces[6][4] = {
        {{c.x + e.x, c.y - e.y, c.z - e.z}, {c.x + e.x, c.y + e.y, c.z - e.z},
         {c.x + e.x, c.y + e.y, c.z + e.z}, {c.x + e.x, c.y - e.y, c.z + e.z}},
        {{c.x - e.x, c.y - e.y, c.z + e.z}, {c.x - e.x, c.y + e.y, c.z + e.z},
         {c.x - e.x, c.y + e.y, c.z - e.z}, {c.x - e.x, c.y - e.y, c.z - e.z}},
        {{c.x - e.x, c.y + e.y, c.z - e.z}, {c.x + e.x, c.y + e.y, c.z - e.z},
         {c.x + e.x, c.y + e.y, c.z + e.z}, {c.x - e.x, c.y + e.y, c.z + e.z}},
        {{c.x - e.x, c.y - e.y, c.z + e.z}, {c.x + e.x, c.y - e.y, c.z + e.z},
         {c.x + e.x, c.y - e.y, c.z - e.z}, {c.x - e.x, c.y - e.y, c.z - e.z}},
        {{c.x - e.x, c.y - e.y, c.z + e.z}, {c.x - e.x, c.y + e.y, c.z + e.z},
         {c.x + e.x, c.y + e.y, c.z + e.z}, {c.x + e.x, c.y - e.y, c.z + e.z}},
        {{c.x + e.x, c.y - e.y, c.z - e.z}, {c.x + e.x, c.y + e.y, c.z - e.z},
         {c.x - e.x, c.y + e.y, c.z - e.z}, {c.x - e.x, c.y - e.y, c.z - e.z}},
    };
    const Vec3 normals[6] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
    };
    for (int face = 0; face < 6; ++face) {
        const Vec3& a = faces[face][0];
        const Vec3& b = faces[face][1];
        const Vec3& c2 = faces[face][2];
        const Vec3& d = faces[face][3];
        out.push_back({a, normals[face], color, kind, 0.0f});
        out.push_back({b, normals[face], color, kind, 0.0f});
        out.push_back({c2, normals[face], color, kind, 0.0f});
        out.push_back({a, normals[face], color, kind, 0.0f});
        out.push_back({c2, normals[face], color, kind, 0.0f});
        out.push_back({d, normals[face], color, kind, 0.0f});
    }
}

// A box turned about Y. Rocks are the cheapest object that reads as terrain: an axis-aligned box looks like a
// crate, the same box turned 20 degrees looks like a stone.
// A lantern is a lantern, not a glowing cube: a post, a base plate, four corner bars, a cap, and the lit glass
// inside. A bare emissive box in mid-air reads as a floating marker - which is exactly what it looked like - and a
// single object with a frame and a stand reads as something a person hung there.
void push_lantern(std::vector<Vertex>& out, const Level& level, const Lantern& lantern) {
    const Vec3 centre = lantern.position;
    const Vec3 core_half{0.11f, 0.20f, 0.11f};
    const Vec3 iron{0.10f, 0.085f, 0.075f};

    // Post from the ground up to the base. Sunk a little so the foot never floats on a slope.
    const f32 ground = ground_height(level, centre);
    const f32 post_height = std::max(centre.y - core_half.y - 0.18f - ground, 0.15f);
    AABB post{};
    post.min = Vec3{centre.x - 0.035f, ground - 0.05f, centre.z - 0.035f};
    post.max = Vec3{centre.x + 0.035f, ground - 0.05f + post_height, centre.z + 0.035f};
    push_box(out, post, iron * 0.85f);

    // Base and cap plates.
    AABB base{};
    base.min = Vec3{centre.x - 0.15f, post.max.y - 0.02f, centre.z - 0.15f};
    base.max = Vec3{centre.x + 0.15f, post.max.y + 0.05f, centre.z + 0.15f};
    push_box(out, base, iron);

    AABB cap{};
    cap.min = Vec3{centre.x - 0.16f, centre.y + core_half.y + 0.10f, centre.z - 0.16f};
    cap.max = Vec3{centre.x + 0.16f, centre.y + core_half.y + 0.16f, centre.z + 0.16f};
    push_box(out, cap, iron);

    // Four corner bars: the frame the glass is held in.
    for (int corner = 0; corner < 4; ++corner) {
        const f32 sign_x = (corner & 1) != 0 ? 1.0f : -1.0f;
        const f32 sign_z = (corner & 2) != 0 ? 1.0f : -1.0f;
        AABB bar{};
        bar.min = Vec3{centre.x + sign_x * 0.125f - 0.018f, cap.min.y - 0.18f,
                       centre.z + sign_z * 0.125f - 0.018f};
        bar.max = Vec3{centre.x + sign_x * 0.125f + 0.018f, cap.min.y, centre.z + sign_z * 0.125f + 0.018f};
        push_box(out, bar, iron);
    }

    // The glass: the only emissive part, and it sits inside the frame so the frame silhouettes it.
    AABB glass{};
    glass.min = centre - core_half;
    glass.max = centre + core_half;
    push_box(out, glass, Vec3{2.6f, 1.45f, 0.45f});
}

void push_box_rotated(std::vector<Vertex>& out, const Vec3& centre, const Vec3& half, f32 yaw,
                      const Vec3& color, f32 kind = 0.0f) {
    const f32 cosine = std::cos(yaw);
    const f32 sine = std::sin(yaw);
    const auto rotate = [&](Vec3 local) {
        return Vec3{centre.x + local.x * cosine - local.z * sine, centre.y + local.y,
                    centre.z + local.x * sine + local.z * cosine};
    };
    const Vec3 corners[8] = {
        {-half.x, -half.y, -half.z}, {half.x, -half.y, -half.z}, {half.x, half.y, -half.z},
        {-half.x, half.y, -half.z},  {-half.x, -half.y, half.z}, {half.x, -half.y, half.z},
        {half.x, half.y, half.z},    {-half.x, half.y, half.z},
    };
    Vec3 local_corners[8];
    for (int index = 0; index < 8; ++index) {
        local_corners[index] = rotate(corners[index]);
    }
    // Top plus four sides: the underside of a rock on the ground is never visible and would double the triangles.
    const int quads[6][4] = {
        {3, 2, 6, 7},  // top
        {0, 1, 5, 4},  // bottom (kept: a rock can sit on a mound edge)
        {0, 3, 7, 4}, {1, 2, 6, 5}, {0, 1, 2, 3}, {4, 5, 6, 7},
    };
    for (const auto& quad : quads) {
        const Vec3& a = local_corners[quad[0]];
        const Vec3& b = local_corners[quad[1]];
        const Vec3& c = local_corners[quad[2]];
        const Vec3& d = local_corners[quad[3]];
        // Orient the normal away from the box centre by the computed sign rather than trusting the winding: a face
        // whose normal pointed inward was lit by nothing, which is why the rock tops rendered as dark patches.
        Vec3 normal = normalize(cross(b - a, c - a));
        const Vec3 face_centre{(a.x + b.x + c.x + d.x) * 0.25f, (a.y + b.y + c.y + d.y) * 0.25f,
                               (a.z + b.z + c.z + d.z) * 0.25f};
        if (dot(normal, face_centre - centre) < 0.0f) {
            normal = Vec3{-normal.x, -normal.y, -normal.z};
        }
        out.push_back({a, normal, color, kind, 0.0f});
        out.push_back({b, normal, color, kind, 0.0f});
        out.push_back({c, normal, color, kind, 0.0f});
        out.push_back({a, normal, color, kind, 0.0f});
        out.push_back({c, normal, color, kind, 0.0f});
        out.push_back({d, normal, color, kind, 0.0f});
    }
}

void push_ground(std::vector<Vertex>& out, const Level& level, f32 half, u32 segments) {
    // A low-tessellation undulation keeps the ground from looking flat without raising the count: every vertex
    // is 36 bytes, and 32x32 is roughly 36k vertices for the whole floor.
    const f32 step = (2.0f * half) / static_cast<f32>(segments);
    for (u32 z = 0; z < segments; ++z) {
        for (u32 x = 0; x < segments; ++x) {
            const f32 x0 = -half + static_cast<f32>(x) * step;
            const f32 z0 = -half + static_cast<f32>(z) * step;
            const f32 x1 = x0 + step;
            const f32 z1 = z0 + step;
            // The same height function the player walks on: a floor mesh that disagrees with the ground query
            // either buries the grass or leaves it floating, and both read as a broken level.
            const auto height = [&level](f32 px, f32 pz) {
                return ground_height(level, Vec3{px, 0.0f, pz});
            };
            const f32 h00 = height(x0, z0);
            const f32 h10 = height(x1, z0);
            const f32 h01 = height(x0, z1);
            const f32 h11 = height(x1, z1);
            // Finite-difference normal from the height field: a flat normal on an undulating floor is why a
            // ground plane looks like a sticker.
            const f32 dx = height(x1, z0) - h00;
            const f32 dz = height(x0, z1) - h00;
            const Vec3 n = normalize(Vec3{-dx / step, 1.0f, -dz / step});
            const Vec3 color{0.34f, 0.26f, 0.18f};
            out.push_back({{x0, h00, z0}, n, color, 0.0f, 0.0f});
            out.push_back({{x1, h10, z0}, n, color, 0.0f, 0.0f});
            out.push_back({{x1, h11, z1}, n, color, 0.0f, 0.0f});
            out.push_back({{x0, h00, z0}, n, color, 0.0f, 0.0f});
            out.push_back({{x1, h11, z1}, n, color, 0.0f, 0.0f});
            out.push_back({{x0, h01, z1}, n, color, 0.0f, 0.0f});
        }
    }
}

} // namespace

AABB gate_bounds(const Level& level) {
    AABB bounds{};
    bounds.min = Vec3{level.gate.position.x - level.gate.half_width, 0.0f,
                      level.gate.position.z - 0.35f};
    bounds.max = Vec3{level.gate.position.x + level.gate.half_width, level.gate.half_height,
                      level.gate.position.z + 0.35f};
    return bounds;
}

bool SceneRender::create(rhi::Device& device, const Level& level, const std::filesystem::path& shader_dir,
                         bool scatter_rocks, rhi::DescriptorSetLayout* shadow_layout,
                         rhi::DescriptorSet* shadow_set) {
    std::vector<Vertex> vertices;
    // 96 segments over 80 m is a 0.83 m cell: fine enough that grass roots sit on the triangle they stand on.
    push_ground(vertices, level, 40.0f, 180u);
    for (const Solid& solid : level.solids) {
        const Vec3 color =
            solid.material == 0u ? Vec3{0.52f, 0.44f, 0.38f}
                                 : (solid.material == 1u ? Vec3{0.42f, 0.34f, 0.26f} : Vec3{0.3f, 0.32f, 0.4f});
        push_box(vertices, solid.bounds, color);
    }
    // Rocks: scattered along the floor with a size distribution skewed towards small stones and a few boulders that
    // break the corridor's straight lines. They do not collide - the player walks over them - because a rift floor
    // strewn with invisible walls is worse than one that looks stony.
    {
        std::mt19937 rock_rng(level.seed ^ 0x2545f491u);
        std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
        std::uniform_real_distribution<f32> signed_unit(-1.0f, 1.0f);
        const auto inside_any_solid = [&level](const Vec3& point) {
            for (const Solid& solid : level.solids) {
                const AABB& b = solid.bounds;
                if (point.x > b.min.x && point.x < b.max.x && point.z > b.min.z && point.z < b.max.z) {
                    return true;
                }
            }
            return false;
        };
        const u32 rock_count = scatter_rocks ? 420u : 0u;
        for (u32 index = 0; index < rock_count; ++index) {
            const f32 z = level.spawn.z - unit(rock_rng) * 64.0f;
            const f32 x = signed_unit(rock_rng) * 6.8f;
            const Vec3 point{x, 0.0f, z};
            if (inside_any_solid(point)) {
                continue;
            }
            // Cubed distribution: many pebbles, few boulders.
            const f32 scale = 0.04f + unit(rock_rng) * unit(rock_rng) * 0.17f;
            // Flattened and partly buried: a stone sitting proud of the soil reads as a block, a stone sunk in
            // it reads as a stone.
            const Vec3 half{scale * (0.9f + unit(rock_rng) * 1.1f), scale * (0.42f + unit(rock_rng) * 0.45f),
                            scale * (0.9f + unit(rock_rng) * 1.1f)};
            const f32 yaw = unit(rock_rng) * 6.2831853f;
            const Vec3 centre{x, ground_height(level, point) + half.y * 0.20f, z};
            // Stones are paler and greyer than the soil: without a value difference the eye reads them as lumps of
            // the same dirt, which is exactly what happened before.
            const f32 tint = 0.80f + unit(rock_rng) * 0.45f;
            push_pebble(vertices, centre, half, unit(rock_rng) * 7.0f + yaw,
                        Vec3{0.92f * tint, 0.88f * tint, 0.82f * tint});
        }
    }

    // Lanterns and the gate are drawn as emissive solids rather than as extra lights: a light that can be seen
    // *is* the source, and glowing geometry reads as light even before a bloom chain exists. Emissive vertices are
    // marked by a colour above 1.0, which no lit albedo can reach, so the shader needs no extra attribute.
    for (const Lantern& lantern : level.lanterns) {
        push_lantern(vertices, level, lantern);
    }
    {
        const AABB bounds = gate_bounds(level);
        push_box(vertices, bounds, level.gate.open ? Vec3{2.2f, 2.6f, 1.6f} : Vec3{0.9f, 1.2f, 0.8f});
    }
    const Mat4 light = SunShadows::light_view_projection();
    for (Vertex& vertex : vertices) {
        vertex.shadow = shadow_coordinate(light, vertex.position);
    }
    vertex_count_ = vertices.size();

    vertex_buffer_ = device.create_buffer(vertices.data(),
                                          static_cast<u32>(vertices.size() * sizeof(Vertex)),
                                          rhi::BufferUsage::Vertex);
    if (!vertex_buffer_) {
        WHALE_LOG_ERROR("render", "failed to create the rift vertex buffer");
        return false;
    }

    const std::vector<u8> vertex_code = read_binary_file(shader_dir / "scene.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_dir / "scene.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("render", "scene shaders missing in {}", shader_dir.string());
        return false;
    }

    static const rhi::VertexAttribute attributes[] = {
        {0, 0u, rhi::VertexFormat::Float3},
        {1, 12u, rhi::VertexFormat::Float3},
        {2, 24u, rhi::VertexFormat::Float3},
        {3, 36u, rhi::VertexFormat::Float2},
        {4, 44u, rhi::VertexFormat::Float4},
    };
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.attributes = attributes;
    desc.vertex_stride = sizeof(Vertex);
    desc.depth_test = true;
    desc.depth_write = true;
    // The scene pass uses a negative-height viewport to match Vulkan's +Y-down clip space, which reverses triangle
    // winding: culling the front face is culling the back face once the flip is in place. Getting this wrong is
    // invisible on boxes (they have six faces) and removes the floor entirely, which is exactly what happened.
    desc.cull_front_faces = true;
    desc.cull_back_faces = false;
    desc.push_constant_size = sizeof(ScenePushConstants);
    // The rift lands in the post chain's HDR target, so the pipeline must declare that format; a pipeline built for
    // the swapchain format cannot be drawn into a float target.
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    if (shadow_layout != nullptr) {
        const rhi::DescriptorSetLayout* layout_ptr = shadow_layout;
        desc.descriptor_layouts = std::span<const rhi::DescriptorSetLayout*>(&layout_ptr, 1u);
    }
    pipeline_ = device.create_pipeline(desc);
    shadow_set_ = shadow_set;
    if (!pipeline_) {
        WHALE_LOG_ERROR("render", "failed to create the rift pipeline");
        return false;
    }
    const std::vector<u8> sky_vert_code = read_binary_file(shader_dir / "sky.vert.spv");
    const std::vector<u8> sky_frag_code = read_binary_file(shader_dir / "sky.frag.spv");
    if (!sky_vert_code.empty() && !sky_frag_code.empty()) {
        rhi::PipelineDesc sky_desc;
        sky_desc.vertex_spirv = sky_vert_code;
        sky_desc.fragment_spirv = sky_frag_code;
        sky_desc.vertex_stride = 0;
        sky_desc.depth_test = false;
        sky_desc.depth_write = false;
        sky_desc.cull_back_faces = false;
        sky_desc.push_constant_size = sizeof(SkyPush);
        sky_desc.use_swapchain_format = false;
        sky_desc.color_format = rhi::TextureFormat::Rgba16Float;
        sky_pipeline_ = device.create_pipeline(sky_desc);
        if (!sky_pipeline_) {
            // The sky is optional: without it the frame still shows the rift, so this is a warning, not a failure.
            WHALE_LOG_WARN("render", "failed to create the sky pipeline; the frame will have no sky");
        }
    } else {
        WHALE_LOG_WARN("render", "sky shaders missing in {}", shader_dir.string());
    }
    return true;
}

void SceneRender::draw_sky(rhi::CommandList& commands, const SkyPush& push) {
    if (!sky_pipeline_) {
        return;
    }
    commands.bind_pipeline(*sky_pipeline_);
    commands.push_constants(&push, sizeof(push));
    // Three vertices, no vertex buffer: the sky vertex shader builds the triangle from gl_VertexIndex.
    commands.draw(3);
}

void SceneRender::draw(rhi::CommandList& commands, const ScenePushConstants& push) {
    commands.bind_pipeline(*pipeline_);
    if (shadow_set_ != nullptr) {
        commands.bind_descriptor_set(0u, *shadow_set_);
    }
    commands.bind_vertex_buffer(*vertex_buffer_);
    commands.push_constants(&push, sizeof(push));
    commands.draw(static_cast<u32>(vertex_count_));
}

void nearest_lanterns(const std::vector<Lantern>& lanterns, const Vec3& eye, Vec4* fill) {
    for (u32 slot = 0; slot < 4u; ++slot) {
        fill[slot] = Vec4{};
    }
    u32 count = 0;
    for (const Lantern& lantern : lanterns) {
        const f32 dx = lantern.position.x - eye.x;
        const f32 dz = lantern.position.z - eye.z;
        const f32 sq = dx * dx + dz * dz;
        if (count < 4u) {
            fill[count] = Vec4{lantern.position.x, lantern.position.y, lantern.position.z, lantern.radius};
            ++count;
            continue;
        }
        // Replace the farthest of the current four: the rift is long, so distance ordering is meaningful here.
        u32 farthest = 0;
        f32 farthest_sq = -1.0f;
        for (u32 slot = 0; slot < 4u; ++slot) {
            const f32 sx = fill[slot].x - eye.x;
            const f32 sz = fill[slot].z - eye.z;
            const f32 candidate = sx * sx + sz * sz;
            if (candidate > farthest_sq) {
                farthest_sq = candidate;
                farthest = slot;
            }
        }
        if (sq < farthest_sq) {
            fill[farthest] = Vec4{lantern.position.x, lantern.position.y, lantern.position.z,
                                  lantern.radius};
        }
    }
}

} // namespace lantern_rift
