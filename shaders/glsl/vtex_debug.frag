#version 450
#extension GL_GOOGLE_include_directive : require

// --vtex-debug views. View 0 is the legacy split preview: the left half samples
// the virtual texture over the same UV range as the textured surface, the right
// half shows the residency state of the page selected for that UV.
//   green  = direct hit (the requested page is resident)
//   yellow = ancestor fallback
//   red    = no valid entry (only reachable below a one-page budget)
// View 1 is the sampled texture only; view 2 is the legacy residency half only.
//
// View 5 is the full page-state heat map: every mip level is a horizontal band
// (rows are page rows), the x axis is the page column, and the colour carries
// both state and LRU recency:
//   green  = direct page, brighter when recently touched
//   amber  = resident ancestor, brighter when recently touched
//   red    = no valid entry
// A legend strip at the bottom shows the two direct-recency endpoints, the
// ancestor colour and the missing colour.

#define VTEX_SET 0
#include "vtex.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

vec3 vtex_heat_color(uint flags, float age) {
    if ((flags & 1u) == 0u) {
        return vec3(0.55, 0.05, 0.05);
    }
    if ((flags & 2u) != 0u) {
        return vec3(0.02 + 0.10 * age, 0.22 + 0.73 * age, 0.16 + 0.14 * age);
    }
    return vec3(0.35 + 0.60 * age, 0.20 + 0.50 * age, 0.02 + 0.04 * age);
}

vec3 vtex_legend(float x, float y) {
    // y is 0 at the bottom of the legend strip, 1 at its top.
    const float local = (y - 0.18) / 0.64;
    if (local >= 0.0 && local <= 1.0) {
        if (x >= 0.03 && x <= 0.16) {
            return vtex_heat_color(3u, 1.0); // fresh direct
        }
        if (x >= 0.18 && x <= 0.31) {
            return vtex_heat_color(3u, 0.0); // stale direct
        }
        if (x >= 0.33 && x <= 0.46) {
            return vtex_heat_color(1u, 0.8); // ancestor
        }
        if (x >= 0.48 && x <= 0.61) {
            return vtex_heat_color(0u, 0.0); // missing
        }
        // Recency ramp for a direct page: fresh on the left, stale on the right.
        if (x >= 0.66 && x <= 0.97) {
            const float age = 1.0 - clamp((x - 0.66) / 0.31, 0.0, 1.0);
            return vtex_heat_color(3u, age);
        }
    }
    return vec3(0.035, 0.04, 0.05);
}

vec4 vtex_heat_map() {
    const float legend_height = 0.11;
    // v_uv is top-left origin, so the legend lives in the last band.
    if (v_uv.y > 1.0 - legend_height) {
        const vec3 color = vtex_legend(v_uv.x, (1.0 - v_uv.y) / legend_height);
        return vec4(color, 1.0);
    }

    const float rows = max(vtex.debug_params.y, 1.0);
    const float heat_y = v_uv.y / max(1.0 - legend_height, 1.0e-4);
    const float row_f = clamp(heat_y, 0.0, 0.999999) * rows;
    const uint row = uint(floor(row_f));
    const uint mip_count = uint(max(vtex.table_params.y, 1.0));

    uint mip = 0u;
    uint row_offset = 0u;
    uint page_y = 0u;
    bool found = false;
    for (uint level = 0u; level < 32u; ++level) {
        if (level >= mip_count) {
            break;
        }
        const uint level_rows = uint(max(vtex.mip_info[level].w, 1.0));
        if (row < row_offset + level_rows) {
            mip = level;
            page_y = row - row_offset;
            found = true;
            break;
        }
        row_offset += level_rows;
    }
    if (!found) {
        return vec4(0.035, 0.04, 0.05, 1.0);
    }

    const uint max_pages_x = uint(max(vtex.table_params.x, 1.0));
    const uint pages_x = uint(max(vtex.mip_info[mip].z, 1.0));
    const uint page_x = min(uint(clamp(v_uv.x, 0.0, 0.999999) * float(max_pages_x)), max_pages_x - 1u);
    if (page_x >= pages_x) {
        // Empty part of a short row: alternate a faint mip tint so the bands
        // are still readable.
        const float band = 0.05 + 0.02 * float(mip & 1u);
        return vec4(band, band * 1.05, band * 1.25, 1.0);
    }

    const ivec2 table_coord =
        ivec2(int(page_x) * 2, int(vtex.mip_meta[mip].x + 0.5) + int(page_y));
    const uvec4 t0 = vtex_fetch_table(table_coord);
    const uvec4 t1 = vtex_fetch_table(table_coord + ivec2(1, 0));
    const float age = float(t1.a) / 255.0;
    vec3 color = vtex_heat_color(t1.b, age);
    // Row separators make adjacent page rows distinguishable at 720p.
    if (fract(row_f) < 0.14) {
        color = mix(color, vec3(0.02), 0.45);
    }
    return vec4(color, 1.0);
}

void main() {
    const uint view = uint(max(vtex.debug_params.x, 0.0) + 0.5);
    if (view == 5u) {
        out_color = vtex_heat_map();
        return;
    }

    // Cover the floor's 10x UV tiling so the preview overlaps the pages the
    // scene actually streams.
    const vec2 uv = vec2(v_uv.x * 2.0, v_uv.y) * 10.0;
    // Pin the preview to mip 3 (or the coarsest available level) so the
    // residency half shows pages that a 720p view actually streams, instead of
    // a mip that no screen tile ever requests.
    const float preview_mip = min(3.0, max(vtex.table_params.y - 1.0, 0.0));
    const float mip_scale = exp2(preview_mip);
    const vec2 texture_size = max(vtex.mip_info[0].xy, vec2(1.0));
    const vec2 ddx = vec2(mip_scale / texture_size.x, 0.0);
    const vec2 ddy = vec2(0.0, mip_scale / texture_size.y);

    if (view == 1u) {
        out_color = sample_virtual_texture(uv, ddx, ddy);
        return;
    }

    const bool residency_view = view == 2u || v_uv.x >= 0.5;
    if (!residency_view) {
        out_color = sample_virtual_texture(uv, ddx, ddy);
        return;
    }

    const vec2 preview_uv = view == 2u ? vec2(v_uv.x * 2.0, v_uv.y) * 10.0 : uv;
    uint flags = 0u;
    uint mip = 0u;
    const vec4 sampled = vtex_sample_impl(preview_uv, ddx, ddy, flags, mip);
    vec3 color = vec3(0.85, 0.08, 0.06);
    if ((flags & 1u) != 0u) {
        color = (flags & 2u) != 0u ? vec3(0.05, 0.75, 0.15) : vec3(0.95, 0.65, 0.05);
    }

    // Mip tint: brighter coarse levels, so a screenshot can tell which level
    // feedback selected without a second overlay.
    const float mip_tint = 1.0 - float(mip) / max(1.0, vtex.table_params.y - 1.0);
    out_color = vec4(color * (0.55 + 0.45 * mip_tint) + sampled.rgb * 0.08, 1.0);
}
