#version 450

// Lantern Rift - vegetation vertex stage.
//
// A blade arrives as three segments (nine vertices) and is bent here: the root is pinned, the tip travels, and the
// curve is evaluated at t^2 so the blade arcs instead of hinging. Wind is two scales - a slow sway per plant and a
// travelling gust front that lays whole swathes of the field over as it crosses.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 view;     // xyz camera forward, w ambient
    vec4 wind;     // x strength, y time, z gust frequency
    vec4 camera;   // xyz eye, w blade scale
} pc;

layout(location = 0) in vec3 in_anchor;
layout(location = 1) in vec2 in_side_along;  // x side (-1/+1), y along the blade (0..1)
layout(location = 2) in vec2 in_shape;       // x width, y height
layout(location = 3) in vec4 in_params;      // x kind, y palette, z seed, w ambient occlusion
layout(location = 4) in vec4 in_shadow;      // baked light-space shadow coordinate

layout(location = 0) out vec3 v_world;
layout(location = 1) out float v_up;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out float v_kind;
layout(location = 4) out float v_palette;
layout(location = 5) out float v_seed;
layout(location = 6) out vec4 v_shadow;
layout(location = 7) out vec3 v_normal;
layout(location = 8) out float v_ao;

float hash2(vec2 p) {
    p = fract(p * vec2(233.34, 851.73));
    p += dot(p, p + 23.45);
    return fract(p.x * p.y);
}

void main() {
    const float kind = in_params.x;
    const float palette = in_params.y;
    const float seed = in_params.z;
    const float along = in_side_along.y;
    const float side = in_side_along.x;

    v_kind = kind;
    v_palette = palette;
    v_seed = seed;
    v_up = along;
    v_uv = vec2(side * 0.5 + 0.5, along);
    v_shadow = in_shadow;
    v_ao = in_params.w;

    // Rigid wood does not lean or flutter; a leaf card leans a little; a blade does both. Bending a trunk with the
    // grass formula is what once made the dead trees look like oversized grass.
    const float stiffness = kind > 1.5 ? 1.0 : (kind > 0.5 ? 0.55 : 0.0);
    const float flex = 1.0 - stiffness;

    // Near-camera attenuation: a 20 cm blade ten centimetres from the eye covers a third of the screen and reads as
    // an oversized spike. It shrinks towards the eye instead of being clipped, so there is no pop.
    const float eye_distance = length(in_anchor - pc.camera.xyz);
    const float near_scale = smoothstep(0.20, 1.30, eye_distance) * 0.85 + 0.15;

    const float height = in_shape.y * near_scale;
    const float width = in_shape.x * pc.camera.w * (0.40 + 0.60 * near_scale);

    // Lean direction and wind phase are hashed per plant. A dot product with the position - the obvious cheap
    // alternative - makes neighbouring plants lean almost identically, which draws a comb, not a field.
    const float lean_angle = seed * 6.2831853;
    const float lean_amount = flex * (0.05 + 0.45 * fract(seed * 91.7));
    const vec2 lean = vec2(cos(lean_angle), sin(lean_angle)) * lean_amount;

    // The gust front: a wave travelling along the rift. Blades it has reached lie further over, and the effect is
    // smooth in space so it reads as wind crossing the field rather than as every plant shaking.
    const float front = dot(in_anchor.xz, vec2(0.13, 0.21)) - pc.wind.y * 1.15;
    const float gust = 0.5 + 0.5 * sin(front);
    const float flutter = sin(pc.wind.y * (2.1 + seed * 1.4) + seed * 6.2831853) * 0.5;

    const float bend = (gust * gust * 0.75 + flutter * 0.25 + 1.0) * pc.wind.x * flex;
    const float t2 = along * along;

    vec3 world = in_anchor;
    world.xz += lean * height * t2 + vec2(bend, bend * 0.45) * height * t2;
    // The tip drops slightly as it leans: a blade that bends without shortening stretches.
    world.y += height * along * (1.0 - 0.16 * bend * along);

    // Widen across the view. The axis is the camera forward flattened to the ground, not the direction to the blade:
    // the latter is near vertical for a blade under the camera and collapses the cross product.
    vec3 flat_forward = vec3(pc.view.x, 0.0, pc.view.z);
    flat_forward = length(flat_forward) > 0.001 ? normalize(flat_forward) : vec3(0.0, 0.0, -1.0);
    const vec3 across = cross(vec3(0.0, 1.0, 0.0), flat_forward);

    // A blade narrows towards its tip; a leaf card keeps its width (tip_scale is baked into the corner data).
    world += across * side * width * (1.0 - 0.55 * along);

    // The blade face normal: a plant is translucent, so the shader needs to know which way the surface points to
    // darken it when it is edge-on to the sun, not only when it faces away.
    v_normal = normalize(cross(across, vec3(0.0, 1.0, 0.0)));

    gl_Position = pc.view_proj * vec4(world, 1.0);
    v_world = world;
}
