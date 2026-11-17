#version 450

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform AdaptParams {
    float delta_time;
    float key;
    float speed_up;
    float speed_down;
    float compensation;
    float manual_log;
    float reset;
    float metering; // 0 = mean log luminance, 1 = histogram percentile
} params;

layout(set = 0, binding = 1) uniform sampler2D average_log_luminance;
layout(set = 0, binding = 2) uniform sampler2D previous_exposure;
layout(set = 0, binding = 3) uniform sampler2D percentile_log_luminance;

void main() {
    const float average_log = texelFetch(average_log_luminance, ivec2(0), 0).r;
    const float percentile_log = texelFetch(percentile_log_luminance, ivec2(0), 0).r;
    const float metered_log = params.metering > 0.5 ? percentile_log : average_log;
    const float previous = texelFetch(previous_exposure, ivec2(0), 0).r;

    float target = log2(max(params.key, 1.0e-4)) - metered_log + params.compensation;
    float next_log = previous;
    if (params.reset > 0.5) {
        next_log = target;
    } else {
        const float speed = target > previous ? params.speed_up : params.speed_down;
        const float max_step = speed * params.delta_time;
        next_log = previous + clamp(target - previous, -max_step, max_step);
    }
    next_log = clamp(next_log, -10.0, 10.0);
    out_color = vec4(next_log, metered_log, 0.0, 1.0);
}
