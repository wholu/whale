#version 450

// Depth-only vertex stage for the instanced shadow pipeline gate
// (`tests/unit/renderer/test_shadow_pipeline_instanced.cpp`).
//
// It exists because the gate used to reuse `r0_fullscreen.vert`: that module consumes no
// vertex input at all, so the pipeline declared six attribute locations that no stage
// read. The pipeline still built, but the validation layer reported
// "Vertex attribute at location N not consumed by vertex shader" - a real VUID warning
// caused purely by the stand-in module. This stage consumes exactly the locations the test
// declares (0, 2 and the four model-matrix columns at 6..9), so the instanced path is
// exercised and the warning is gone instead of being filtered in the test.
//
// The test never reads a pixel; it only asserts that the instanced request returns its own
// pipeline object, so the position output does not have to mean anything.

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 6) in vec4 in_model0;
layout(location = 7) in vec4 in_model1;
layout(location = 8) in vec4 in_model2;
layout(location = 9) in vec4 in_model3;

void main() {
    // The model matrix arrives as four per-instance columns, which is exactly the layout
    // the shadow cache uses so a whole batch can be drawn with one indirect call.
    const mat4 model = mat4(in_model0, in_model1, in_model2, in_model3);
    const vec4 world = model * vec4(in_position, 1.0);
    // `in_uv` keeps location 2 live so the declaration matches the pipeline state.
    gl_Position = world + vec4(in_uv, 0.0, 0.0);
}
