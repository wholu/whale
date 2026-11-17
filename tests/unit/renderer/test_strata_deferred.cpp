#include "strata/StrataPageDraw.h"
#include "test_framework.h"
#include "whale/asset/Strata.h"
#include "whale/renderer/GBuffer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

asset::CookedMeshLod append_quad(asset::CookedMesh& mesh, const Vec3& origin, u32 material_index) {
    const u32 first_vertex = static_cast<u32>(mesh.vertices.size());
    const u32 first_index = static_cast<u32>(mesh.indices.size());
    const u32 first_submesh = static_cast<u32>(mesh.submeshes.size());

    const Vec3 corners[4] = {
        origin,
        origin + Vec3{1.0f, 0.0f, 0.0f},
        origin + Vec3{0.0f, 1.0f, 0.0f},
        origin + Vec3{1.0f, 1.0f, 0.0f},
    };
    for (u32 corner = 0; corner < 4; ++corner) {
        asset::MeshVertex vertex;
        vertex.position = corners[corner];
        vertex.normal = {0.0f, 0.0f, 1.0f};
        vertex.uv = {corner == 1 || corner == 2 ? 1.0f : 0.0f, corner >= 2 ? 1.0f : 0.0f};
        mesh.vertices.push_back(vertex);
    }
    mesh.indices.insert(mesh.indices.end(), {first_vertex + 0, first_vertex + 1, first_vertex + 2,
                                             first_vertex + 2, first_vertex + 1, first_vertex + 3});
    mesh.submeshes.push_back(asset::CookedSubmesh{first_index, 6, material_index, 0});

    asset::CookedMeshLod lod;
    lod.first_vertex = first_vertex;
    lod.vertex_count = 4;
    lod.first_index = first_index;
    lod.index_count = 6;
    lod.first_submesh = first_submesh;
    lod.submesh_count = 1;
    lod.screen_size = 1.0f;
    lod.geometric_error = 0.0f;
    mesh.lods.push_back(lod);
    return lod;
}

asset::CookedMesh make_two_material_quad() {
    asset::CookedMesh mesh;
 // Both quads share LOD0 so the cluster table holds both materials. The geometry does not
 // overlap: material 0 owns the left quad, material 1 the right one.
    append_quad(mesh, {0.0f, 0.0f, 0.0f}, 0);
    append_quad(mesh, {1.1f, 0.0f, 0.0f}, 1);
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {2.1f, 1.0f, 0.0f};
 // A single LOD record spanning both submeshes matches the sample's `make_strata` fixture.
    asset::CookedMeshLod lod;
    lod.first_vertex = 0;
    lod.vertex_count = static_cast<u32>(mesh.vertices.size());
    lod.first_index = 0;
    lod.index_count = static_cast<u32>(mesh.indices.size());
    lod.first_submesh = 0;
    lod.submesh_count = static_cast<u32>(mesh.submeshes.size());
    lod.screen_size = 1.0f;
    mesh.lods = {lod};
    return mesh;
}

asset::StrataView make_front_view() {
    asset::StrataView view;
    const Vec3 eye{1.05f, 0.5f, 3.0f};
    const Vec3 target{1.05f, 0.5f, 0.0f};
    view.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
                           Mat4::look_at_rh(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    view.eye = eye;
    view.forward = normalize(target - eye);
    view.viewport_height = 720.0f;
    view.tan_half_fov_y = std::tan(1.0471976f * 0.5f);
    view.near_plane = 0.1f;
    view.error_px = 1.0e6f; // Leaf-only fixture: select every cluster in the frustum.
    return view;
}

} // namespace

namespace {

// The normal matrix the degenerate fallback produces: the mat3 part identity (the
// shader reads `mat3(normalMatrix)`, which is the upper-left 3x3 only) and the
// translation column cleared. The fourth ROW is not read by mat3() and may hold
// anything - the existing translation path already leaves the negated translation
// there - so it is deliberately not checked here.
bool is_identity_like(const Mat4& value) {
    const Mat4 identity = Mat4::identity();
    constexpr usize kColMajor[9] = {0u, 1u, 2u, 4u, 5u, 6u, 8u, 9u, 10u};
    for (const usize index : kColMajor) {
        if (std::fabs(value.m[index] - identity.m[index]) > 1.0e-6f) {
            return false;
        }
    }
    return std::fabs(value.m[12]) < 1.0e-6f && std::fabs(value.m[13]) < 1.0e-6f &&
           std::fabs(value.m[14]) < 1.0e-6f && std::fabs(value.m[15] - 1.0f) < 1.0e-6f;
}

} // namespace

// A Strata indirect draw reuses gbuffer.frag unchanged. These checks pin the conventions the
// shader must follow so a future Strata-specific pipeline cannot silently drift from mesh draws.
TEST_CASE(strata_gbuffer_normal_uses_inverse_transpose_under_scale) {
    const Mat4 model = Mat4::scale({3.0f, 1.0f, 0.5f});
    const Mat4 nm = normal_matrix(model);
    const Vec3 local_normal = normalize(Vec3{1.0f, 1.0f, 0.0f});
    const Vec3 world_normal = gbuffer_world_normal(nm, local_normal);

    CHECK_NEAR(length(world_normal), 1.0f, 1.0e-5f);
 // The inverse transpose gives (1/3, 1, 0); transforming the normal as a direction would give
 // (3, 1, 0), which is visibly wrong on a non-uniformly scaled mesh.
    const Vec3 naive = normalize(model.transform_direction(local_normal));
    CHECK(dot(world_normal, naive) < 0.999f);
    CHECK_NEAR(world_normal.x / world_normal.y, 1.0f / 3.0f, 1.0e-5f);

 // A tangent orthogonal in object space stays orthogonal after the scale when the normal uses
 // the inverse transpose and the tangent uses the model matrix.
    const Vec3 local_tangent = normalize(Vec3{1.0f, -1.0f, 0.0f});
    const Vec3 world_tangent = normalize(model.transform_direction(local_tangent));
    CHECK_NEAR(dot(world_normal, world_tangent), 0.0f, 1.0e-5f);
}

TEST_CASE(strata_gbuffer_material_params_propagate) {
    MaterialUniforms uniforms;
    uniforms.model = Mat4::translation({4.0f, 2.0f, -1.0f});
    uniforms.normal_matrix = normal_matrix(uniforms.model);
    uniforms.base_color = {0.4f, 0.5f, 0.6f, 0.8f};
    uniforms.params = {0.7f, 0.4f, 1.0f, 0.5f}; // metallic, roughness, normal scale, AO
    uniforms.flags = MaterialFlagOcclusion | MaterialFlagNoShadow;

    const Vec4 orm{0.8f, 0.5f, 0.6f, 1.0f}; // R AO, G roughness, B metallic
    const Vec4 base_texture{1.0f, 0.5f, 2.0f, 0.25f};
    const GBufferAttributes surface = gbuffer_surface(uniforms, Vec3{0.0f, 0.0f, 1.0f}, orm, base_texture);

    CHECK_NEAR(surface.albedo.x, 0.4f, 1.0e-6f);
    CHECK_NEAR(surface.albedo.y, 0.25f, 1.0e-6f);
    CHECK_NEAR(surface.albedo.z, 1.2f, 1.0e-6f);
    CHECK_NEAR(surface.opacity, 0.2f, 1.0e-6f);
    CHECK_NEAR(surface.roughness, 0.2f, 1.0e-6f); // params.y * orm.g
    CHECK_NEAR(surface.metallic, 0.42f, 1.0e-6f); // params.x * orm.b
    CHECK_NEAR(surface.ao, 0.9f, 1.0e-6f);        // 1 + strength * (orm.r - 1)
    CHECK((surface.flags & static_cast<u32>(GBufferMaterialFlag::NoShadow)) != 0);
    CHECK_NEAR(surface.world_normal.z, 1.0f, 1.0e-6f);

 // Albedo is the material base colour times the texture and never the model matrix, so an
 // indirect Strata draw does not apply the instance placement twice.
    MaterialUniforms translated = uniforms;
    translated.model = Mat4::scale({5.0f, 0.5f, 2.0f});
    translated.normal_matrix = normal_matrix(translated.model);
    const GBufferAttributes moved = gbuffer_surface(translated, Vec3{0.0f, 0.0f, 1.0f}, orm, base_texture);
    CHECK_NEAR(moved.albedo.x, surface.albedo.x, 1.0e-6f);
    CHECK_NEAR(moved.albedo.y, surface.albedo.y, 1.0e-6f);
    CHECK_NEAR(moved.albedo.z, surface.albedo.z, 1.0e-6f);
}

// The normal matrix is the inverse transpose only when the model matrix is
// invertible. A degenerate model has no inverse, and the inverse answers with a
// zero matrix - which the shader turns into a zero normal for every vertex, so the
// object shades with nothing anywhere saying why.
//

// ("GeometryCore TMatrix3: add Inverse(bool&, RealType) to surface success/failure

// This is the second production
// caller of the report it added, after Scene::set_parent_preserve_world.
TEST_CASE(strata_normal_matrix_refuses_a_degenerate_model) {
 // A scale of zero on any axis is not invertible.
    const Mat4 collapsed_x = Mat4::scale({0.0f, 1.0f, 1.0f});
    const Mat4 nm_x = normal_matrix(collapsed_x);
    CHECK(is_identity_like(nm_x));

    const Mat4 collapsed_y = Mat4::scale({1.0f, 0.0f, 1.0f});
    const Mat4 nm_y = normal_matrix(collapsed_y);
    CHECK(is_identity_like(nm_y));

    const Mat4 collapsed_z = Mat4::scale({1.0f, 1.0f, 0.0f});
    const Mat4 nm_z = normal_matrix(collapsed_z);
    CHECK(is_identity_like(nm_z));

 // The all-zero matrix is the degenerate case a caller is most likely to produce
 // by accident, and it must not yield a zero normal matrix.
    const Mat4 nm_zero = normal_matrix(Mat4{});
    CHECK(is_identity_like(nm_zero));

 // The fallback leaves normals defined rather than annihilated: a normal that
 // used to come out zero now comes out unchanged and still unit length.
    const Vec3 local_normal = normalize(Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 world_normal = gbuffer_world_normal(nm_zero, local_normal);
    CHECK_NEAR(length(world_normal), 1.0f, 1.0e-5f);
    CHECK_NEAR(world_normal.y, 1.0f, 1.0e-6f);

 // A nearly-degenerate but invertible model is still handled by the ordinary
 // path, so the refusal is not a blanket "small is bad".
    const Mat4 tiny = Mat4::scale({1.0e-3f, 2.0f, 1.0f});
    const Mat4 nm_tiny = normal_matrix(tiny);
    const Vec3 scaled_tangent = normalize(Vec3{1.0f, 1.0f, 0.0f});
    CHECK_NEAR(length(gbuffer_world_normal(nm_tiny, scaled_tangent)), 1.0f, 1.0e-4f);

 // The ordinary cases the neighbouring suite pins are unchanged: identity and a
 // pure translation leave the normal matrix identity.
    CHECK(is_identity_like(normal_matrix(Mat4::identity())));
    CHECK(is_identity_like(normal_matrix(Mat4::translation({4.0f, 2.0f, -1.0f}))));

 // And a rotation still rotates normals, so the fallback did not become the
 // answer for a matrix that has an inverse.
    const Mat4 rotated = Mat4::rotation_y(1.0f);
    const Vec3 rotated_normal = gbuffer_world_normal(normal_matrix(rotated), Vec3{1.0f, 0.0f, 0.0f});
    CHECK_NEAR(rotated_normal.x, std::cos(1.0f), 1.0e-5f);
    CHECK_NEAR(rotated_normal.z, -std::sin(1.0f), 1.0e-5f);
}

TEST_CASE(strata_gbuffer_velocity_matches_forward_convention) {
    const Mat4 view =
        Mat4::look_at_rh(Vec3{0.0f, 0.0f, 5.0f}, Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f);
    const Mat4 view_projection = projection * view;
    const Vec3 local_position{0.0f, 0.0f, 0.0f};

 // Moving +X in world space moves the point right in UV space.
    const Vec2 right =
        gbuffer_velocity(view_projection, view_projection, Mat4::translation({1.0f, 0.0f, 0.0f}),
                         Mat4::identity(), local_position);
    CHECK(right.x > 0.0f);
    CHECK_NEAR(right.y, 0.0f, 1.0e-6f);

 // Moving +Y in world space moves the point up in NDC. pbr.vert flips Y for the negative-height
 // viewport, so the stored velocity is negative.
    const Vec2 up = gbuffer_velocity(view_projection, view_projection, Mat4::translation({0.0f, 1.0f, 0.0f}),
                                     Mat4::identity(), local_position);
    CHECK(up.y < 0.0f);
    CHECK_NEAR(up.x, 0.0f, 1.0e-6f);

 // Unchanged current/previous transforms produce exactly zero motion.
    const Mat4 model = Mat4::translation({0.5f, 0.25f, 0.0f});
    const Vec2 still = gbuffer_velocity(view_projection, view_projection, model, model, local_position);
    CHECK_NEAR(still.x, 0.0f, 1.0e-7f);
    CHECK_NEAR(still.y, 0.0f, 1.0e-7f);
}

// The courtyard overexposure fix (c384cdc) relies on one culler per submesh: each culler filters
// by material_index, so a shared culler would only ever keep the last bound material. This test
// pins the CPU-side partition the filter depends on: cluster records carry a material, and the
// material-filtered cut sets are disjoint and contained in their submesh index ranges.
TEST_CASE(strata_cull_batches_stay_isolated_per_material) {
    const asset::CookedMesh mesh = make_two_material_quad();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));

    asset::StrataCut cut;
    REQUIRE(asset::cut_clusters(strata, make_front_view(), cut, &error));
    REQUIRE(!cut.clusters.empty());

    std::array<std::vector<u32>, 2> per_material;
    for (const u32 cluster_index : cut.clusters) {
        REQUIRE(cluster_index < strata.clusters.size());
        const asset::StrataCluster& cluster = strata.clusters[cluster_index];
        REQUIRE(cluster.material_index < mesh.submeshes.size());
        per_material[cluster.material_index].push_back(cluster_index);
    }

    CHECK(!per_material[0].empty());
    CHECK(!per_material[1].empty());
    CHECK(per_material[0].size() + per_material[1].size() == cut.clusters.size());
 // No cluster index is selected by both material batches (the culler's material filter is a
 // strict partition of the cluster table, mirroring strata_cull.comp's early-out).
    std::vector<u32> union_of_batches;
    union_of_batches.insert(union_of_batches.end(), per_material[0].begin(), per_material[0].end());
    union_of_batches.insert(union_of_batches.end(), per_material[1].begin(), per_material[1].end());
    std::sort(union_of_batches.begin(), union_of_batches.end());
    CHECK(std::adjacent_find(union_of_batches.begin(), union_of_batches.end()) == union_of_batches.end());

    for (usize material = 0; material < per_material.size(); ++material) {
        const asset::CookedSubmesh& submesh = mesh.submeshes[material];
        for (const u32 cluster_index : per_material[material]) {
            const asset::StrataCluster& cluster = strata.clusters[cluster_index];
            CHECK(cluster.first_index >= submesh.first_index);
            CHECK(cluster.first_index + cluster.index_count <= submesh.first_index + submesh.index_count);
            CHECK(cluster.index_count > 0);
        }
    }
}

// The deferred page GBuffer path is only allowed for the static, opaque, per-material
// stream the page vertex stage can decode. This matrix pins every gate independently so
// skinned, virtual-textured, alpha-masked and bindless items cannot silently switch.
TEST_CASE(strata_deferred_page_draw_capability_matrix) {
    using namespace whale::renderer::strata;

    StrataDeferredPageDrawCaps supported;
    supported.product_has_geometry_pages = true;
    supported.culler_pool_valid = true;
    supported.page_pipeline_ready = true;
    supported.opaque = true;
    supported.skinned = false;
    supported.skin_cache = false;
    supported.product_has_skin_stream = false;
    supported.skinned_page_pipeline_ready = false;
    supported.palette_bound = true;
    supported.virtual_textured = false;
    supported.page_vtex_pipeline_ready = false;
    supported.vtex_descriptor_valid = false;
    supported.bindless = false;
    supported.alpha_mask = false;
    supported.material_representable = true;
    supported.frame_graph_deferred = true;

    const auto page = [](const StrataDeferredPageDrawCaps& caps) {
        return select_strata_deferred_page_draw(caps).path == StrataDeferredPageDrawPath::PageGeometry;
    };
    const auto flat = [](const StrataDeferredPageDrawCaps& caps) {
        return select_strata_deferred_page_draw(caps).path == StrataDeferredPageDrawPath::Flat;
    };

    CHECK(page(supported));
    CHECK(select_strata_deferred_page_draw(supported).reason != nullptr);

 // Every unsupported product / device gate falls back to the flat indexed draw.
    StrataDeferredPageDrawCaps no_product = supported;
    no_product.product_has_geometry_pages = false;
    CHECK(flat(no_product));
    CHECK(std::string(select_strata_deferred_page_draw(no_product).reason).find("geometry pages") !=
          std::string::npos);

    StrataDeferredPageDrawCaps bad_pool = supported;
    bad_pool.culler_pool_valid = false;
    CHECK(flat(bad_pool));

    StrataDeferredPageDrawCaps no_pipeline = supported;
    no_pipeline.page_pipeline_ready = false;
    CHECK(flat(no_pipeline));

    StrataDeferredPageDrawCaps forward = supported;
    forward.frame_graph_deferred = false;
    CHECK(flat(forward));

 // A skinned item is representable once the product carries a skin stream,
 // the SKINNING page module is ready and the set-1 palette is bound.
    StrataDeferredPageDrawCaps skinned_page = supported;
    skinned_page.skinned = true;
    skinned_page.product_has_skin_stream = true;
    skinned_page.skinned_page_pipeline_ready = true;
    CHECK(page(skinned_page));

 // Missing skin data, a missing skinned module or an unbound palette must
 // each fall back to the flat indexed draw.
    StrataDeferredPageDrawCaps no_skin_stream = skinned_page;
    no_skin_stream.product_has_skin_stream = false;
    CHECK(flat(no_skin_stream));
    CHECK(std::string(select_strata_deferred_page_draw(no_skin_stream).reason).find("skin stream") !=
          std::string::npos);

    StrataDeferredPageDrawCaps no_skinned_pipeline = skinned_page;
    no_skinned_pipeline.skinned_page_pipeline_ready = false;
    CHECK(flat(no_skinned_pipeline));
    CHECK(std::string(select_strata_deferred_page_draw(no_skinned_pipeline).reason)
              .find("skinned page pipeline") != std::string::npos);

    StrataDeferredPageDrawCaps no_palette = skinned_page;
    no_palette.palette_bound = false;
    CHECK(flat(no_palette));
    CHECK(std::string(select_strata_deferred_page_draw(no_palette).reason).find("palette") !=
          std::string::npos);

 // The GPU skin cache evaluates the palette into per-vertex cache buffers;
 // the page vertex stage cannot fetch those, so it keeps the flat draw.
    StrataDeferredPageDrawCaps skin_cache = skinned_page;
    skin_cache.skin_cache = true;
    CHECK(flat(skin_cache));
    CHECK(std::string(select_strata_deferred_page_draw(skin_cache).reason).find("skin cache") !=
          std::string::npos);

 // Virtual texturing pages through the existing VIRTUAL_TEXTURE permutation once its
 // page pipeline compiled for this item's class and the runtime descriptor is valid.
    StrataDeferredPageDrawCaps vtex = supported;
    vtex.virtual_textured = true;
    vtex.page_vtex_pipeline_ready = true;
    vtex.vtex_descriptor_valid = true;
    CHECK(page(vtex));
    CHECK(std::string(select_strata_deferred_page_draw(vtex).reason) == "page geometry");

 // Missing VTEX page permutation or descriptor falls back to the flat VTEX draw.
    StrataDeferredPageDrawCaps no_vtex_pipeline = vtex;
    no_vtex_pipeline.page_vtex_pipeline_ready = false;
    CHECK(flat(no_vtex_pipeline));
    CHECK(std::string(select_strata_deferred_page_draw(no_vtex_pipeline).reason).find("VTEX page pipeline") !=
          std::string::npos);

    StrataDeferredPageDrawCaps no_vtex_descriptor = vtex;
    no_vtex_descriptor.vtex_descriptor_valid = false;
    CHECK(flat(no_vtex_descriptor));
    CHECK(std::string(select_strata_deferred_page_draw(no_vtex_descriptor).reason).find("VTEX descriptor") !=
          std::string::npos);

 // A skinned VTEX item uses the skinned page module and the same VTEX descriptor gate.
    StrataDeferredPageDrawCaps skinned_vtex = vtex;
    skinned_vtex.skinned = true;
    skinned_vtex.product_has_skin_stream = true;
    skinned_vtex.skinned_page_pipeline_ready = true;
    skinned_vtex.palette_bound = true;
    CHECK(page(skinned_vtex));

 // The page pipeline is the per-material set-1 path, never the shared array.
    StrataDeferredPageDrawCaps bindless = supported;
    bindless.bindless = true;
    CHECK(flat(bindless));

 // Cutouts page through the ALPHA_MASK fragment module once that page
 // permutation compiled and the material is representable.
    StrataDeferredPageDrawCaps alpha = supported;
    alpha.opaque = false;
    alpha.alpha_mask = true;
    alpha.alpha_page_pipeline_ready = true;
    alpha.alpha_material_representable = true;
    CHECK(page(alpha));
    CHECK(std::string(select_strata_deferred_page_draw(alpha).reason) == "page geometry");

    StrataDeferredPageDrawCaps no_alpha_pipeline = alpha;
    no_alpha_pipeline.alpha_page_pipeline_ready = false;
    CHECK(flat(no_alpha_pipeline));
    CHECK(
        std::string(select_strata_deferred_page_draw(no_alpha_pipeline).reason).find("alpha page pipeline") !=
        std::string::npos);

    StrataDeferredPageDrawCaps alpha_toon = alpha;
    alpha_toon.alpha_material_representable = strata_page_alpha_material_representable(ShaderPermutationToon);
    CHECK(!alpha_toon.alpha_material_representable);
    CHECK(flat(alpha_toon));
    CHECK(std::string(select_strata_deferred_page_draw(alpha_toon).reason).find("alpha material") !=
          std::string::npos);

 // No combined page ALPHA_MASK+VIRTUAL_TEXTURE module exists, so the cutout
 // keeps the flat VTEX draw even when the page VTEX permutation is ready.
    StrataDeferredPageDrawCaps alpha_vtex = alpha;
    alpha_vtex.virtual_textured = true;
    alpha_vtex.page_vtex_pipeline_ready = true;
    alpha_vtex.vtex_descriptor_valid = true;
    CHECK(flat(alpha_vtex));
    CHECK(std::string(select_strata_deferred_page_draw(alpha_vtex).reason).find("alpha VTEX") !=
          std::string::npos);

 // Bindless cutouts likewise keep the flat array draw.
    StrataDeferredPageDrawCaps alpha_bindless = alpha;
    alpha_bindless.bindless = true;
    CHECK(flat(alpha_bindless));
    CHECK(std::string(select_strata_deferred_page_draw(alpha_bindless).reason).find("bindless") !=
          std::string::npos);

 // A skinned cutout pages through the SKINNING page module paired with the
 // same cutout fragment module. Every gate stays independent: the skin
 // stream, the skinned page module, the cutout permutation, the palette and
 // the material representation each keep the flat draw with their own reason.
    StrataDeferredPageDrawCaps skinned_alpha = alpha;
    skinned_alpha.skinned = true;
    skinned_alpha.product_has_skin_stream = true;
    skinned_alpha.skinned_page_pipeline_ready = true;
    skinned_alpha.palette_bound = true;
    skinned_alpha.alpha_skinned_page_pipeline_ready = true;
    CHECK(page(skinned_alpha));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha).reason) == "page geometry");

    StrataDeferredPageDrawCaps skinned_alpha_no_cutout = skinned_alpha;
    skinned_alpha_no_cutout.alpha_skinned_page_pipeline_ready = false;
    CHECK(flat(skinned_alpha_no_cutout));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_no_cutout).reason)
              .find("skinned alpha page pipeline") != std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_no_module = skinned_alpha;
    skinned_alpha_no_module.skinned_page_pipeline_ready = false;
    CHECK(flat(skinned_alpha_no_module));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_no_module).reason)
              .find("skinned page pipeline") != std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_no_stream = skinned_alpha;
    skinned_alpha_no_stream.product_has_skin_stream = false;
    CHECK(flat(skinned_alpha_no_stream));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_no_stream).reason).find("skin stream") !=
          std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_no_palette = skinned_alpha;
    skinned_alpha_no_palette.palette_bound = false;
    CHECK(flat(skinned_alpha_no_palette));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_no_palette).reason).find("palette") !=
          std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_toon = skinned_alpha;
    skinned_alpha_toon.alpha_material_representable =
        strata_page_alpha_material_representable(ShaderPermutationAlphaMask | ShaderPermutationToon);
    CHECK(!skinned_alpha_toon.alpha_material_representable);
    CHECK(flat(skinned_alpha_toon));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_toon).reason).find("alpha material") !=
          std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_vtex = skinned_alpha;
    skinned_alpha_vtex.virtual_textured = true;
    skinned_alpha_vtex.page_vtex_pipeline_ready = true;
    skinned_alpha_vtex.vtex_descriptor_valid = true;
    CHECK(flat(skinned_alpha_vtex));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_vtex).reason).find("alpha VTEX") !=
          std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_bindless = skinned_alpha;
    skinned_alpha_bindless.bindless = true;
    CHECK(flat(skinned_alpha_bindless));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_bindless).reason).find("bindless") !=
          std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_skin_cache = skinned_alpha;
    skinned_alpha_skin_cache.skin_cache = true;
    CHECK(flat(skinned_alpha_skin_cache));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_skin_cache).reason).find("skin cache") !=
          std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_no_product = skinned_alpha;
    skinned_alpha_no_product.product_has_geometry_pages = false;
    CHECK(flat(skinned_alpha_no_product));
    CHECK(std::string(select_strata_deferred_page_draw(skinned_alpha_no_product).reason)
              .find("geometry pages") != std::string::npos);

    StrataDeferredPageDrawCaps skinned_alpha_bad_pool = skinned_alpha;
    skinned_alpha_bad_pool.culler_pool_valid = false;
    CHECK(flat(skinned_alpha_bad_pool));
    CHECK(
        std::string(select_strata_deferred_page_draw(skinned_alpha_bad_pool).reason).find("geometry pool") !=
        std::string::npos);

 // A material the opaque gbuffer.frag cannot evaluate keeps the flat GBuffer draw.
    StrataDeferredPageDrawCaps toon = supported;
    toon.material_representable = strata_page_material_representable(ShaderPermutationToon);
    CHECK(!toon.material_representable);
    CHECK(flat(toon));
    CHECK(strata_page_material_representable(ShaderPermutationNormalMap | ShaderPermutationDoubleSided));
    CHECK(!strata_page_material_representable(ShaderPermutationTransmission));
    CHECK(!strata_page_material_representable(ShaderPermutationClearcoat));
    CHECK(strata_page_alpha_material_representable(ShaderPermutationAlphaMask | ShaderPermutationNormalMap |
                                                   ShaderPermutationDoubleSided));
    CHECK(!strata_page_alpha_material_representable(ShaderPermutationAlphaMask | ShaderPermutationToon));
    CHECK(!strata_page_alpha_material_representable(ShaderPermutationAlphaMask | ShaderPermutationClearcoat));
}

// Forward page selection shares the same gates. This matrix pins the VTEX page case and the
// missing-pipeline/descriptor fallbacks without requiring a GPU or a frame graph.
TEST_CASE(strata_forward_page_draw_capability_matrix) {
    using namespace whale::renderer::strata;

    StrataPageDrawCaps supported;
    supported.product_has_geometry_pages = true;
    supported.culler_pool_valid = true;
    supported.page_pipeline_ready = true;
    supported.opaque = true;
    supported.material_representable = true;

    const auto page = [](const StrataPageDrawCaps& caps) {
        return select_strata_page_draw(caps).path == StrataPageDrawPath::PageGeometry;
    };
    CHECK(page(supported));

 // Bindless materials need a page pipeline that can fetch the shared array.
 // The cap is contract-only until that permutation is compiled, so the flat
 // fallback remains the default.
    StrataPageDrawCaps bindless_cap = supported;
    bindless_cap.bindless = true;
    CHECK(!page(bindless_cap));
    CHECK(std::string(select_strata_page_draw(bindless_cap).reason).find("bindless") !=
          std::string::npos);
    bindless_cap.bindless_page_pipeline_ready = true;
    CHECK(page(bindless_cap));

    StrataPageDrawCaps vtex = supported;
    vtex.virtual_textured = true;
    vtex.page_vtex_pipeline_ready = true;
    vtex.vtex_descriptor_valid = true;
    CHECK(page(vtex));

    StrataPageDrawCaps no_pipeline = vtex;
    no_pipeline.page_vtex_pipeline_ready = false;
    CHECK(!page(no_pipeline));
    CHECK(std::string(select_strata_page_draw(no_pipeline).reason).find("VTEX page pipeline") !=
          std::string::npos);

    StrataPageDrawCaps no_descriptor = vtex;
    no_descriptor.vtex_descriptor_valid = false;
    CHECK(!page(no_descriptor));
    CHECK(std::string(select_strata_page_draw(no_descriptor).reason).find("VTEX descriptor") !=
          std::string::npos);

 // Bindless VTEX keeps the flat path even when the VTEX page module is ready.
    StrataPageDrawCaps bindless = vtex;
    bindless.bindless = true;
    CHECK(!page(bindless));

 // The forward page library loads pbr.<permutation>.frag.spv, so the cutout
 // permutation is the flat ALPHA_MASK module with the page vertex stage.
    StrataPageDrawCaps alpha = supported;
    alpha.opaque = false;
    alpha.alpha_mask = true;
    alpha.alpha_page_pipeline_ready = true;
    alpha.alpha_material_representable = true;
    CHECK(page(alpha));

    StrataPageDrawCaps no_alpha_pipeline = alpha;
    no_alpha_pipeline.alpha_page_pipeline_ready = false;
    CHECK(!page(no_alpha_pipeline));
    CHECK(std::string(select_strata_page_draw(no_alpha_pipeline).reason).find("alpha page pipeline") !=
          std::string::npos);

    StrataPageDrawCaps alpha_vtex = alpha;
    alpha_vtex.virtual_textured = true;
    alpha_vtex.page_vtex_pipeline_ready = true;
    alpha_vtex.vtex_descriptor_valid = true;
    CHECK(!page(alpha_vtex));
    CHECK(std::string(select_strata_page_draw(alpha_vtex).reason).find("alpha VTEX") != std::string::npos);

    StrataPageDrawCaps alpha_bindless = alpha;
    alpha_bindless.bindless = true;
    CHECK(!page(alpha_bindless));
    CHECK(std::string(select_strata_page_draw(alpha_bindless).reason).find("bindless") != std::string::npos);

 // The forward page library loads the same cutout fragment modules, so a
 // skinned cutout pages through the SKINNING page vertex module. The cutout
 // permutation is reported per class, so a missing one keeps the flat draw.
    StrataPageDrawCaps skinned_alpha = alpha;
    skinned_alpha.skinned = true;
    skinned_alpha.product_has_skin_stream = true;
    skinned_alpha.skinned_page_pipeline_ready = true;
    skinned_alpha.palette_bound = true;
    skinned_alpha.alpha_skinned_page_pipeline_ready = true;
    CHECK(page(skinned_alpha));
    CHECK(std::string(select_strata_page_draw(skinned_alpha).reason) == "page geometry");

    StrataPageDrawCaps skinned_alpha_no_cutout = skinned_alpha;
    skinned_alpha_no_cutout.alpha_skinned_page_pipeline_ready = false;
    CHECK(!page(skinned_alpha_no_cutout));
    CHECK(std::string(select_strata_page_draw(skinned_alpha_no_cutout).reason)
              .find("skinned alpha page pipeline") != std::string::npos);

    StrataPageDrawCaps skinned_alpha_no_module = skinned_alpha;
    skinned_alpha_no_module.skinned_page_pipeline_ready = false;
    CHECK(!page(skinned_alpha_no_module));
    CHECK(
        std::string(select_strata_page_draw(skinned_alpha_no_module).reason).find("skinned page pipeline") !=
        std::string::npos);

    StrataPageDrawCaps skinned_alpha_no_stream = skinned_alpha;
    skinned_alpha_no_stream.product_has_skin_stream = false;
    CHECK(!page(skinned_alpha_no_stream));
    CHECK(std::string(select_strata_page_draw(skinned_alpha_no_stream).reason).find("skin stream") !=
          std::string::npos);

    StrataPageDrawCaps skinned_alpha_no_palette = skinned_alpha;
    skinned_alpha_no_palette.palette_bound = false;
    CHECK(!page(skinned_alpha_no_palette));
    CHECK(std::string(select_strata_page_draw(skinned_alpha_no_palette).reason).find("palette") !=
          std::string::npos);

    StrataPageDrawCaps skinned_alpha_bindless = skinned_alpha;
    skinned_alpha_bindless.bindless = true;
    CHECK(!page(skinned_alpha_bindless));
    CHECK(std::string(select_strata_page_draw(skinned_alpha_bindless).reason).find("bindless") !=
          std::string::npos);
}

// Transparent (blended) materials are an opt-in, default-off page capability. Both caps
// default to false, so existing builds keep every transparent item on the flat blended draw
// until a transparent page pipeline is compiled and the ready flag is set. The gate is mirrored
// in the deferred caps and forwarded through the shared selector.
TEST_CASE(strata_transparent_page_draw_capability_gate) {
    using namespace whale::renderer::strata;

 // Forward graph: non-transparent baseline still pages.
    StrataPageDrawCaps supported;
    supported.product_has_geometry_pages = true;
    supported.culler_pool_valid = true;
    supported.page_pipeline_ready = true;
    supported.opaque = true;
    supported.material_representable = true;

    const auto forward_page = [](const StrataPageDrawCaps& caps) {
        return select_strata_page_draw(caps).path == StrataPageDrawPath::PageGeometry;
    };
    CHECK(forward_page(supported)); // non-transparent unchanged

 // A transparent item with no ready pipeline keeps the flat draw and names the gate.
    StrataPageDrawCaps transparent = supported;
    transparent.opaque = false;
    transparent.transparent = true;
    CHECK(!forward_page(transparent));
    CHECK(std::string(select_strata_page_draw(transparent).reason).find("transparent") !=
          std::string::npos);

 // Opting in with a ready pipeline lets the same item page.
    transparent.transparent_page_pipeline_ready = true;
    CHECK(forward_page(transparent));
    CHECK(std::string(select_strata_page_draw(transparent).reason) == "page geometry");

 // Deferred graph mirrors both fields and forwards them with frame_graph_deferred true.
    StrataDeferredPageDrawCaps deferred;
    deferred.product_has_geometry_pages = true;
    deferred.culler_pool_valid = true;
    deferred.page_pipeline_ready = true;
    deferred.opaque = true;
    deferred.material_representable = true;
    deferred.frame_graph_deferred = true;

    const auto deferred_page = [](const StrataDeferredPageDrawCaps& caps) {
        return select_strata_deferred_page_draw(caps).path == StrataDeferredPageDrawPath::PageGeometry;
    };
    CHECK(deferred_page(deferred)); // non-transparent unchanged

    StrataDeferredPageDrawCaps deferred_transparent = deferred;
    deferred_transparent.opaque = false;
    deferred_transparent.transparent = true;
    CHECK(!deferred_page(deferred_transparent));
    CHECK(std::string(select_strata_deferred_page_draw(deferred_transparent).reason).find("transparent") !=
          std::string::npos);

    deferred_transparent.transparent_page_pipeline_ready = true;
    CHECK(deferred_page(deferred_transparent));

 // The frame_graph_deferred gate still takes priority: a transparent item in a forward
 // frame graph keeps the flat draw regardless of the transparent caps.
    StrataDeferredPageDrawCaps deferred_forward = deferred_transparent;
    deferred_forward.frame_graph_deferred = false;
    CHECK(!deferred_page(deferred_forward));
    CHECK(std::string(select_strata_deferred_page_draw(deferred_forward).reason)
              .find("forward frame graph") != std::string::npos);

 // v2: a transparent VTEX item keeps the flat path until a combined
 // transparent+VTEX permutation is explicitly marked ready. The alpha path
 // already had the equivalent gate; transparent was missing it.
    StrataPageDrawCaps transparent_vtex = transparent;
    transparent_vtex.virtual_textured = true;
    transparent_vtex.page_vtex_pipeline_ready = true;
    transparent_vtex.vtex_descriptor_valid = true;
    CHECK(!forward_page(transparent_vtex));
    CHECK(std::string(select_strata_page_draw(transparent_vtex).reason)
              .find("transparent VTEX") != std::string::npos);
    transparent_vtex.transparent_vtex_page_pipeline_ready = true;
    CHECK(forward_page(transparent_vtex));

 // Deferred caps forward the new flag through the shared selector.
    StrataDeferredPageDrawCaps deferred_vtex = deferred_transparent;
    deferred_vtex.virtual_textured = true;
    deferred_vtex.page_vtex_pipeline_ready = true;
    deferred_vtex.vtex_descriptor_valid = true;
    CHECK(!deferred_page(deferred_vtex));
    deferred_vtex.transparent_vtex_page_pipeline_ready = true;
    CHECK(deferred_page(deferred_vtex));

 // the reference leaves translucent bindless as a TODO: a transparent bindless item must not
 // silently take a page path. The ordinary bindless page pipeline being ready is
 // not enough; the dedicated transparent+bindless cap defaults to false.
    StrataPageDrawCaps transparent_bindless = transparent;
    transparent_bindless.bindless = true;
    transparent_bindless.bindless_page_pipeline_ready = true;
    CHECK(!forward_page(transparent_bindless));
    CHECK(std::string(select_strata_page_draw(transparent_bindless).reason).find("bindless") !=
          std::string::npos);

 // Opting in lets the same item page once every other gate is ready.
    transparent_bindless.transparent_bindless_page_pipeline_ready = true;
    CHECK(forward_page(transparent_bindless));
    CHECK(std::string(select_strata_page_draw(transparent_bindless).reason) == "page geometry");

 // The deferred selector forwards the new flag through the shared selector: the
 // same default-off fallback and the same opt-in page path.
    StrataDeferredPageDrawCaps deferred_transparent_bindless = deferred_transparent;
    deferred_transparent_bindless.bindless = true;
    deferred_transparent_bindless.bindless_page_pipeline_ready = true;
    CHECK(!deferred_page(deferred_transparent_bindless));
    CHECK(std::string(select_strata_deferred_page_draw(deferred_transparent_bindless).reason)
              .find("bindless") != std::string::npos);
    deferred_transparent_bindless.transparent_bindless_page_pipeline_ready = true;
    CHECK(deferred_page(deferred_transparent_bindless));
    CHECK(std::string(select_strata_deferred_page_draw(deferred_transparent_bindless).reason) ==
          "page geometry");

 // Regression: a non-bindless transparent item still pages on the existing
 // transparent_page_pipeline_ready cap alone, with the new flag left false.
    StrataPageDrawCaps transparent_non_bindless = transparent;
    CHECK(transparent_non_bindless.transparent);
    CHECK(transparent_non_bindless.transparent_page_pipeline_ready);
    CHECK(!transparent_non_bindless.bindless);
    CHECK(!transparent_non_bindless.transparent_bindless_page_pipeline_ready);
    CHECK(forward_page(transparent_non_bindless));
}

// CPU oracle for the values the page GBuffer path feeds into gbuffer.frag. The GPU test
// compares the two raster paths; this pins the material-table inputs they share and the
// decoded page position/normal that the vertex stage produces.
TEST_CASE(strata_page_gbuffer_cpu_oracle_matches_material_contract) {
    const asset::CookedMesh mesh = make_two_material_quad();
    asset::StrataAsset strata;
    std::string error;
    REQUIRE(asset::build_cluster_hierarchy(mesh, strata, {}, &error));
    REQUIRE(strata.has_geometry());

    std::vector<asset::StrataDecodedVertex> decoded;
    REQUIRE(asset::decode_strata_geometry_page(strata, 0, decoded, &error));
    REQUIRE(!decoded.empty());

    renderer::MaterialUniforms uniforms;
    uniforms.base_color = {0.8f, 0.6f, 0.4f, 1.0f};
    uniforms.params = {0.55f, 0.35f, 1.0f, 0.75f}; // metallic, roughness, normal scale, AO
    uniforms.flags = static_cast<u32>(renderer::MaterialFlagOcclusion);
    const Vec4 orm{0.8f, 0.5f, 0.6f, 1.0f}; // AO, roughness, metallic
    const Vec4 base_texture{1.0f, 0.5f, 2.0f, 1.0f};

    const renderer::GBufferAttributes surface =
        renderer::gbuffer_surface(uniforms, decoded[0].normal, orm, base_texture);
    CHECK_NEAR(surface.albedo.x, 0.8f, 1.0e-6f);
    CHECK_NEAR(surface.albedo.y, 0.3f, 1.0e-6f);
    CHECK_NEAR(surface.albedo.z, 0.8f, 1.0e-6f);
    CHECK_NEAR(surface.opacity, 1.0f, 1.0e-6f);
    CHECK_NEAR(surface.roughness, 0.175f, 1.0e-6f);
    CHECK_NEAR(surface.metallic, 0.33f, 1.0e-6f);
    CHECK_NEAR(surface.ao, 0.85f, 1.0e-6f);
    CHECK_NEAR(dot(normalize(decoded[0].normal), Vec3{0.0f, 0.0f, 1.0f}), 1.0f, 1.0e-3f);

    const Mat4 model = Mat4::translation({0.0f, 0.0f, 0.0f});
    const Mat4 prev_model = Mat4::translation({0.1f, 0.0f, 0.0f});
    const Mat4 view =
        Mat4::look_at_rh(Vec3{1.05f, 0.5f, 3.0f}, Vec3{1.05f, 0.5f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f);
    const Vec2 still =
        renderer::gbuffer_velocity(projection * view, projection * view, model, model, decoded[0].position);
    CHECK_NEAR(still.x, 0.0f, 1.0e-7f);
    CHECK_NEAR(still.y, 0.0f, 1.0e-7f);
    const Vec2 velocity = renderer::gbuffer_velocity(projection * view, projection * view, model, prev_model,
                                                     decoded[0].position);
    CHECK(length(velocity) > 0.0f);
}
