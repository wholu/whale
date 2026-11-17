#pragma once

// Per-item selection for the Strata page-geometry paths. The forward page draw and the
// flat indexed draw predate this helper; the deferred GBuffer path was the first consumer.
// Its purpose is to make every gate explicit and testable instead of an inline condition
// that can silently drift between the two frame graphs.
//
// The page vertex stage (shaders/glsl/strata_geometry.vert) decodes positions, normals,
// UVs and a tangent handedness from the geometry pool. Its SKINNING permutation adds the
// optional per-vertex joint/weight stream and applies the set-1 binding-5 palette used by
// pbr_skinned.vert. A page draw still cannot evaluate a GPU skin cache or a bindless
// material array. Opaque geometry uses the opaque fragment module; an alpha-masked item
// pages through the existing cutout module (pbr.<permutation>.frag.spv with ALPHA_MASK=1
// forward, gbuffer_alpha.frag deferred) and binds the same set-1 material texture
// descriptors as the flat alpha draw. The cutout module is independent of the vertex
// source, so a skinned cutout item pages through the SKINNING page vertex module plus
// the same cutout fragment module; it needs its own pipeline for that class because the
// static page pipeline pairs the static vertex module with the cutout module. Alpha VTEX
// keeps the flat path because the shipped page VTEX families have no combined
// ALPHA_MASK permutation. Virtual texturing is representable through the existing
// VIRTUAL_TEXTURE fragment permutations: the forward page pipeline binds the runtime's
// set 4 and the deferred page pipeline binds its set 2, exactly like the flat VTEX draws.
// A VTEX item therefore pages only when that permutation compiled for its
// static/skinned class and the runtime descriptor set is valid. Transparent (blended)
// materials have no page permutation yet and keep the flat draw unless the opt-in
// transparent_page_pipeline_ready cap is set. A transparent bindless item additionally
// needs transparent_bindless_page_pipeline_ready: translucent bindless is a TODO in the reference
// and must not silently take a page path.

#include "whale/renderer/Material.h"

namespace whale::renderer::strata {

inline constexpr u32 kStrataPageUnsupportedMaterialPermutations =
    ShaderPermutationAlphaMask | ShaderPermutationToon | kShaderPermutationLobeMask |
    ShaderPermutationTransmission;

// The ALPHA_MASK page permutation reuses the flat cutout fragment module
// (pbr.<permutation>.frag.spv with ALPHA_MASK=1 in the forward graph and
// gbuffer_alpha.frag.spv in the deferred graph). Alpha cutout and double-sided
// are therefore representable; toon, layered lobes and transmission still need
// the flat forward permutation.
inline constexpr u32 kStrataPageAlphaUnsupportedMaterialPermutations =
    ShaderPermutationToon | kShaderPermutationLobeMask;

// True when gbuffer.frag's opaque PBR permutation is a faithful evaluator for this
// material. Double-sided and normal-mapped materials are representable: the fragment
// module already handles both. Toon, layered lobes, transmission and alpha cutouts are
// not, because they live in other fragment permutations.
[[nodiscard]] constexpr bool strata_page_material_representable(u32 shader_permutation) {
    return (shader_permutation & kStrataPageUnsupportedMaterialPermutations) == 0u;
}

// True when the flat ALPHA_MASK fragment module can shade this material through
// the page vertex stage. The cutout test, alpha texture slot and material block
// are the flat draw's; only the vertex source changes.
[[nodiscard]] constexpr bool strata_page_alpha_material_representable(u32 shader_permutation) {
    return (shader_permutation & kStrataPageAlphaUnsupportedMaterialPermutations) == 0u;
}

enum class StrataPageDrawPath {
    PageGeometry,
    Flat,
};

// Shared page-draw gates for the forward and deferred graphs.
struct StrataPageDrawCaps {
 // The product carried a geometry section (not merely a cluster page table).
    bool product_has_geometry_pages = false;
 // The culler accepted the geometry pool, page table and descriptor set.
    bool culler_pool_valid = false;
 // The page vertex pipeline for this item's static/skinned class compiled.
    bool page_pipeline_ready = false;
 // Opaque, non-cutout item.
    bool opaque = false;
    bool alpha_mask = false;
 // Transparent (blended) item. A transparent page permutation is contract-only
 // until the renderer compiles it, so a transparent item stays flat by default.
    bool transparent = false;
    bool transparent_page_pipeline_ready = false;
 // v2: the shipped page VTEX modules have no combined transparent+virtual
 // texture permutation. A transparent VTEX item keeps the flat VTEX draw
 // until a caller marks that permutation ready, mirroring the ALPHA_MASK VTEX gate.
    bool transparent_vtex_page_pipeline_ready = false;
 // The ALPHA_MASK page fragment module for this item's static class
 // compiled: pbr.<permutation>.frag.spv with ALPHA_MASK=1 in the forward
 // library, gbuffer_alpha.frag.spv in the deferred graph.
    bool alpha_page_pipeline_ready = false;
 // The ALPHA_MASK page permutation for this item's skinned class compiled:
 // the SKINNING page vertex module paired with the same cutout fragment
 // module. It is a separate pipeline from the static alpha page pipeline,
 // so it is reported separately.
    bool alpha_skinned_page_pipeline_ready = false;
 // The material is representable by the alpha page module. Toon/lobe and
 // transmission materials still need the flat forward permutation.
    bool alpha_material_representable = false;
 // The item has a skeleton. The page path needs the product's skin stream and the
 // skinned page pipeline in addition to the ordinary gates.
    bool skinned = false;
 // The item reads the GPU skin cache, which the page vertex stage cannot fetch.
    bool skin_cache = false;
 // At least one page carries kStrataGeometryFlagSkinned.
    bool product_has_skin_stream = false;
 // The skinned page vertex module compiled and is ready to bind. For a skinned
 // cutout item this reports the vertex module alone; the cutout permutation is
 // the separate alpha_skinned_page_pipeline_ready gate.
    bool skinned_page_pipeline_ready = false;
 // Set 1 binding 5 (the 128-bone palette) is bound for this item.
    bool palette_bound = false;
 // The item samples a virtual-texture page table / atlas. A page draw is allowed once the
 // VTEX page permutation for this item's class compiled and the runtime descriptor set is
 // valid; otherwise the item keeps the flat VTEX draw.
    bool virtual_textured = false;
    bool page_vtex_pipeline_ready = false;
    bool vtex_descriptor_valid = false;
 // No shared bindless material array.
    bool bindless = false;
 // v2 contract: a page pipeline variant that can fetch the material through
 // the shared bindless array. False until the renderer compiles that
 // permutation, so existing builds keep the flat fallback.
    bool bindless_page_pipeline_ready = false;
 // Transparent + bindless is a separate capability: the reference leaves translucent
 // bindless as a TODO, so a blended item must not silently take the bindless
 // page path just because the opaque bindless page permutation is ready.
 // Default-off keeps existing transparent bindless draws on the flat path.
    bool transparent_bindless_page_pipeline_ready = false;
 // strata_page_material_representable() for the item's material permutation. Forward
 // page draws use pbr.*.frag and pass true for every permutation.
    bool material_representable = false;
};

struct StrataPageDraw {
    StrataPageDrawPath path = StrataPageDrawPath::Flat;
    const char* reason = "flat";
};

// Selects the page path for one draw item. The first failing gate wins so a capture or a
// test can name the reason the flat indexed draw was kept. The skin gates come before the
// alpha gates because a skinned cutout item fails both families and the skin reason is the
// more specific one.
[[nodiscard]] constexpr StrataPageDraw select_strata_page_draw(const StrataPageDrawCaps& caps) {
    if (!caps.product_has_geometry_pages) {
        return {StrataPageDrawPath::Flat, "product has no geometry pages"};
    }
    if (!caps.culler_pool_valid) {
        return {StrataPageDrawPath::Flat, "geometry pool unavailable"};
    }
    if (!caps.page_pipeline_ready) {
        return {StrataPageDrawPath::Flat, "page pipeline unavailable"};
    }
    if (caps.skin_cache) {
        return {StrataPageDrawPath::Flat, "GPU skin cache item"};
    }
    if (caps.skinned) {
        if (!caps.product_has_skin_stream) {
            return {StrataPageDrawPath::Flat, "product has no skin stream"};
        }
        if (!caps.skinned_page_pipeline_ready) {
            return {StrataPageDrawPath::Flat, "skinned page pipeline unavailable"};
        }
        if (!caps.palette_bound) {
            return {StrataPageDrawPath::Flat, "skin palette not bound"};
        }
    }
    if (caps.transparent) {
 // Transparent blending is an opt-in, default-off page capability. The page
 // vertex stage has no transparent permutation yet, so without the ready cap
 // the item keeps the flat blended draw. This gate mirrors the alpha case.
        if (!caps.transparent_page_pipeline_ready) {
            return {StrataPageDrawPath::Flat, "transparent page pipeline unavailable"};
        }
 // Translucent bindless is a TODO in the reference: a blended item must not silently
 // take the bindless page path. Require an explicit opt-in cap for this
 // combination, just as for transparent VTEX below.
        if (caps.bindless && !caps.transparent_bindless_page_pipeline_ready) {
            return {StrataPageDrawPath::Flat, "transparent bindless page pipeline unavailable"};
        }
 // v2: no combined transparent+VTEX page permutation ships; keep the
 // flat VTEX draw until a caller explicitly provides one.
        if (caps.virtual_textured && !caps.transparent_vtex_page_pipeline_ready) {
            return {StrataPageDrawPath::Flat, "transparent VTEX page permutation unavailable"};
        }
    } else if (caps.alpha_mask) {
 // The cutout fragment module is the flat draw's; only the vertex source
 // changes. A skinned cutout therefore needs the skinned page permutation:
 // the SKINNING page vertex module paired with the same cutout module.
        if (caps.skinned) {
            if (!caps.alpha_skinned_page_pipeline_ready) {
                return {StrataPageDrawPath::Flat, "skinned alpha page pipeline unavailable"};
            }
        } else if (!caps.alpha_page_pipeline_ready) {
            return {StrataPageDrawPath::Flat, "alpha page pipeline unavailable"};
        }
        if (!caps.alpha_material_representable) {
            return {StrataPageDrawPath::Flat, "alpha material not representable"};
        }
 // The shipped page VTEX modules have no combined ALPHA_MASK permutation
 // in the deferred GBuffer; keep the flat VTEX draw in both graphs so the
 // selection rule stays one contract.
        if (caps.virtual_textured) {
            return {StrataPageDrawPath::Flat, "alpha VTEX page permutation unavailable"};
        }
    } else if (!caps.opaque) {
        return {StrataPageDrawPath::Flat, "not opaque or alpha-masked"};
    }
    if (caps.virtual_textured) {
        if (!caps.page_vtex_pipeline_ready) {
            return {StrataPageDrawPath::Flat, "VTEX page pipeline unavailable"};
        }
        if (!caps.vtex_descriptor_valid) {
            return {StrataPageDrawPath::Flat, "VTEX descriptor unavailable"};
        }
    }
    if (caps.bindless && !caps.bindless_page_pipeline_ready) {
        return {StrataPageDrawPath::Flat, "bindless page pipeline unavailable"};
    }
    if (!caps.alpha_mask && !caps.material_representable) {
        return {StrataPageDrawPath::Flat, "material not representable"};
    }
    return {StrataPageDrawPath::PageGeometry, "page geometry"};
}

enum class StrataDeferredPageDrawPath {
    PageGeometry,
    Flat,
};

struct StrataDeferredPageDrawCaps {
    bool product_has_geometry_pages = false;
    bool culler_pool_valid = false;
    bool page_pipeline_ready = false;
    bool opaque = false;
    bool alpha_mask = false;
    bool transparent = false;
    bool transparent_page_pipeline_ready = false;
    bool transparent_vtex_page_pipeline_ready = false;
    bool alpha_page_pipeline_ready = false;
    bool alpha_skinned_page_pipeline_ready = false;
    bool alpha_material_representable = false;
    bool skinned = false;
    bool skin_cache = false;
    bool product_has_skin_stream = false;
    bool skinned_page_pipeline_ready = false;
    bool palette_bound = false;
    bool virtual_textured = false;
    bool page_vtex_pipeline_ready = false;
    bool vtex_descriptor_valid = false;
    bool bindless = false;
    bool bindless_page_pipeline_ready = false;
    bool transparent_bindless_page_pipeline_ready = false;
    bool material_representable = false;
 // This helper is only valid for the deferred frame graph.
    bool frame_graph_deferred = false;
};

struct StrataDeferredPageDraw {
    StrataDeferredPageDrawPath path = StrataDeferredPageDrawPath::Flat;
    const char* reason = "flat";
};

// Selects the GBuffer path for one draw item. Shares every item gate with the forward
// helper so a skinned item cannot be representable in one graph and not the other.
[[nodiscard]] constexpr StrataDeferredPageDraw
select_strata_deferred_page_draw(const StrataDeferredPageDrawCaps& caps) {
    if (!caps.frame_graph_deferred) {
        return {StrataDeferredPageDrawPath::Flat, "forward frame graph"};
    }
    const StrataPageDraw shared =
        select_strata_page_draw({.product_has_geometry_pages = caps.product_has_geometry_pages,
                                 .culler_pool_valid = caps.culler_pool_valid,
                                 .page_pipeline_ready = caps.page_pipeline_ready,
                                 .opaque = caps.opaque,
                                 .alpha_mask = caps.alpha_mask,
                                 .transparent = caps.transparent,
                                 .transparent_page_pipeline_ready = caps.transparent_page_pipeline_ready,
                                 .transparent_vtex_page_pipeline_ready =
                                     caps.transparent_vtex_page_pipeline_ready,
                                 .alpha_page_pipeline_ready = caps.alpha_page_pipeline_ready,
                                 .alpha_skinned_page_pipeline_ready = caps.alpha_skinned_page_pipeline_ready,
                                 .alpha_material_representable = caps.alpha_material_representable,
                                 .skinned = caps.skinned,
                                 .skin_cache = caps.skin_cache,
                                 .product_has_skin_stream = caps.product_has_skin_stream,
                                 .skinned_page_pipeline_ready = caps.skinned_page_pipeline_ready,
                                 .palette_bound = caps.palette_bound,
                                 .virtual_textured = caps.virtual_textured,
                                 .page_vtex_pipeline_ready = caps.page_vtex_pipeline_ready,
                                 .vtex_descriptor_valid = caps.vtex_descriptor_valid,
                                 .bindless = caps.bindless,
                                 .bindless_page_pipeline_ready = caps.bindless_page_pipeline_ready,
                                 .transparent_bindless_page_pipeline_ready =
                                     caps.transparent_bindless_page_pipeline_ready,
                                 .material_representable = caps.material_representable});
    return {shared.path == StrataPageDrawPath::PageGeometry ? StrataDeferredPageDrawPath::PageGeometry
                                                            : StrataDeferredPageDrawPath::Flat,
            shared.reason};
}

} // namespace whale::renderer::strata
