// Virtual texture page-table indirection and mip selection.
//
// The page table is a nearest-filtered Rgba8 texture. Each virtual page owns
// two texels:
//   texel 0: R = slot low, G = slot high, B = offset x, A = offset y
//   texel 1: R = region x, G = region y, B = flags, A = unused
//
// The resolver on the CPU fills every entry with the finest resident ancestor,
// so this shader only has to honour the stored sub-rectangle. Missing entries
// (only possible below a one-page budget) use the product fallback colour.
//
// Mip selection follows the minor screen axis, offset by the anisotropy that
// the tap budget can cover. The continuous LOD picks a lower and an upper
// level and the two resolved samples are cross-faded. With a ratio above one,
// up to eight taps are spread along the major derivative axis and averaged;
// each tap resolves its own page and ancestor sub-rectangle, so a page that is
// still streaming in does not pop. A tap budget of one reproduces the old
// isotropic trilinear path exactly.

#ifndef VTEX_SET
#define VTEX_SET 4
#endif

layout(set = VTEX_SET, binding = 0, std140) uniform VtexParams {
    vec4 atlas_params;   // atlas width, atlas height, atlas pages x, page size
    vec4 table_params;   // max pages x, mip count, tail mip, table rows
    vec4 fallback;       // linear rgba
    vec4 stats;          // resident pages, resident MB, hit rate, budget MB
    vec4 feedback_plane_origin; // xyz origin, w tile pixels
    vec4 feedback_plane_u;      // xyz axis per one UV unit
    vec4 feedback_plane_v;
    vec4 feedback_plane_normal;
    vec4 feedback_target;       // xy feedback pixels, zw screen pixels
    vec4 feedback_plane_bounds; // uv min xy, uv max zw
    vec4 aniso_params;          // max taps, max aniso log2, enabled, unused
    vec4 debug_params;          // view id, heat rows, heat mips, unused
    vec4 mip_info[32];   // width, height, pages x, pages y
    vec4 mip_meta[32];   // table row offset, first physical page, virtual offset, page count
} vtex;

layout(set = VTEX_SET, binding = 1) uniform sampler2D vtex_page_table;
layout(set = VTEX_SET, binding = 2) uniform sampler2D vtex_atlas;

uvec4 vtex_fetch_table(ivec2 texel) {
    return uvec4(round(texelFetch(vtex_page_table, texel, 0) * 255.0));
}

struct VtexTap {
    vec4 color;
    uint flags;
    bool valid;
};

// Resolves one explicit mip level. The caller picks the level so the same
// function serves the lower and upper halves of the trilinear cross-fade.
VtexTap vtex_sample_level(vec2 uv, uint mip) {
    VtexTap tap;
    tap.color = vtex.fallback;
    tap.flags = 0u;
    tap.valid = false;

    const vec2 pages = max(vtex.mip_info[mip].zw, vec2(1.0));
    // Repeat the virtual product per material UV tile before page selection.
    const vec2 wrapped = fract(uv);
    const vec2 page_space = wrapped * pages;
    const ivec2 page = clamp(ivec2(floor(page_space)), ivec2(0), ivec2(pages) - ivec2(1));
    const ivec2 table_coord =
        ivec2(page.x * 2, int(vtex.mip_meta[mip].x + 0.5) + page.y);
    const uvec4 t0 = vtex_fetch_table(table_coord);
    const uvec4 t1 = vtex_fetch_table(table_coord + ivec2(1, 0));

    tap.flags = t1.b;
    if ((t1.b & 1u) == 0u) {
        return tap;
    }

    const uint slot = t0.r | (t0.g << 8u);
    const vec2 offset = vec2(float(t0.b), float(t0.a));
    const vec2 region = max(vec2(float(t1.r), float(t1.g)), vec2(1.0));
    const vec2 local = clamp(page_space - floor(page_space), vec2(0.0), vec2(0.999999));
    vec2 page_texel = offset + local * region;
    // Keep linear filtering inside the resident sub-rectangle so a page never
    // bleeds into its neighbour's atlas slot.
    page_texel = clamp(page_texel, offset + vec2(0.5), offset + region - vec2(0.5));

    const uint slots_x = max(1u, uint(vtex.atlas_params.z + 0.5));
    const uint slot_x = slot % slots_x;
    const uint slot_y = slot / slots_x;
    const vec2 atlas_texel =
        vec2(float(slot_x), float(slot_y)) * vtex.atlas_params.w + page_texel;
    tap.color = texture(vtex_atlas, atlas_texel / vtex.atlas_params.xy);
    tap.valid = true;
    return tap;
}

// Resolves the lower/upper mip pair at one UV. The returned flags/mip describe
// the level that actually supplied the colour, matching the old trilinear
// contract used by the debug view and the feedback counters.
vec4 vtex_blend_pair(vec2 uv, uint mip_low, uint mip_high, float weight, out uint flags,
                     out uint mip_out) {
    const VtexTap low = vtex_sample_level(uv, mip_low);
    flags = low.flags;
    mip_out = mip_low;
    if (mip_high == mip_low) {
        return low.color;
    }
    const VtexTap high = vtex_sample_level(uv, mip_high);
    if (low.valid && high.valid) {
        return mix(low.color, high.color, weight);
    }
    if (low.valid) {
        return low.color;
    }
    if (high.valid) {
        flags = high.flags;
        mip_out = mip_high;
        return high.color;
    }
    return vtex.fallback;
}

vec4 vtex_sample_impl(vec2 uv, vec2 ddx, vec2 ddy, out uint out_flags, out uint out_mip) {
    out_flags = 0u;
    out_mip = 0u;

    const int mip_count = max(1, int(vtex.table_params.y));
    const vec2 texture_size = max(vtex.mip_info[0].xy, vec2(1.0));
    const vec2 texel_dx = ddx * texture_size;
    const vec2 texel_dy = ddy * texture_size;
    const float len_x = length(texel_dx);
    const float len_y = length(texel_dy);
    const float len_major = max(len_x, len_y);
    const float len_minor = min(len_x, len_y);
    const float major_level = log2(max(len_major, 1.0e-8));
    const float minor_level = log2(max(len_minor, 1.0e-8));

    const int max_taps = max(1, int(vtex.aniso_params.x + 0.5));
    const float ratio_cover = min(major_level - minor_level, max(vtex.aniso_params.y, 0.0));
    const float target_ratio = exp2(max(ratio_cover, 0.0));
    const bool aniso = vtex.aniso_params.z > 0.5 && max_taps > 1 && target_ratio >= 1.5;

    uint taps = 1u;
    if (aniso) {
        while (int(taps) < max_taps && float(taps) < target_ratio - 1.0e-4) {
            taps <<= 1u;
        }
        taps = min(taps, uint(max_taps));
    }

    // One tap keeps the old isotropic reduction (major axis only).
    const float lod = max(major_level - (aniso ? max(ratio_cover, 0.0) : 0.0), 0.0);
    const float clamped_lod = clamp(lod, 0.0, float(mip_count - 1));
    const uint mip_low = uint(floor(clamped_lod));
    const uint mip_high = min(mip_low + 1u, uint(mip_count - 1));
    const float weight = clamped_lod - float(mip_low);
    out_mip = mip_low;

    if (taps <= 1u) {
        return vtex_blend_pair(uv, mip_low, mip_high, weight, out_flags, out_mip);
    }

    // The minor axis already covers one tap width; spread the remaining
    // elongation along the major derivative direction and average the taps.
    const float span = len_minor * (target_ratio - 1.0);
    const vec2 axis = len_x >= len_y ? ddx : ddy;
    const float inv_major = len_major > 1.0e-8 ? 1.0 / len_major : 0.0;
    vec4 sum = vec4(0.0);
    float total = 0.0;
    bool have_representative = false;
    for (int tap = 0; tap < int(taps); ++tap) {
        const float t = (float(tap) + 0.5) / float(taps) - 0.5;
        const vec2 offset = axis * (t * span * inv_major);
        uint tap_flags = 0u;
        uint tap_mip = mip_low;
        const vec4 color = vtex_blend_pair(uv + offset, mip_low, mip_high, weight, tap_flags, tap_mip);
        if ((tap_flags & 1u) == 0u) {
            continue;
        }
        sum += color;
        total += 1.0;
        if (!have_representative || tap == int(taps) / 2) {
            out_flags = tap_flags;
            out_mip = tap_mip;
            have_representative = true;
        }
    }
    if (total > 0.0) {
        return sum / total;
    }
    return vtex.fallback;
}

vec4 sample_virtual_texture(vec2 uv, vec2 ddx, vec2 ddy) {
    uint flags = 0u;
    uint mip = 0u;
    return vtex_sample_impl(uv, ddx, ddy, flags, mip);
}
