// Local fog volume record, tile lookup and per-sample medium evaluation. The record layout is
// mirrored by whale::renderer::local_fog::Record (112 bytes, seven vec4).

struct LocalFogVolumeRecord {
    vec4 center_scale;      // centre xyz, radius
    vec4 axis_x_start;      // local X xyz, start distance
    vec4 axis_y_offset;     // local Y xyz, height offset
    vec4 axis_z_priority;   // local Z xyz, sort priority
    vec4 extinction_phase;  // radial, height, falloff, phase g
    vec4 albedo;            // rgb
    vec4 emissive;          // rgb
};

layout(set = 0, binding = 2, std430) readonly buffer LocalFogVolumeRecordBuffer {
    LocalFogVolumeRecord records[];
} local_fog_records;

layout(set = 0, binding = 3, std430) readonly buffer LocalFogVolumeTileBuffer {
    uint tiles[];
} local_fog_tiles;

struct LocalFogMedium {
    float radial;
    float height;
    float extinction;
};

float local_fog_start(uint index) {
    if (index >= uint(local_fog_records.records.length())) {
        return 0.0;
    }
    return local_fog_records.records[index].axis_x_start.w;
}

LocalFogMedium local_fog_medium(uint index, vec3 world_position) {
    LocalFogMedium medium;
    medium.radial = 0.0;
    medium.height = 0.0;
    medium.extinction = 0.0;
    if (index >= uint(local_fog_records.records.length())) {
        return medium;
    }

    const LocalFogVolumeRecord record = local_fog_records.records[index];
    const vec3 relative = world_position - record.center_scale.xyz;
    const float scale = max(record.center_scale.w, 1.0e-4);
    const vec3 unit_position = vec3(dot(relative, record.axis_x_start.xyz),
                                    dot(relative, record.axis_y_offset.xyz),
                                    dot(relative, record.axis_z_priority.xyz)) /
                               scale;
    const float fade = clamp(1.0 - length(unit_position), 0.0, 1.0);
    if (fade <= 0.0) {
        return medium;
    }

    const float falloff = max(record.extinction_phase.z, 0.01);
    const float local_height =
        dot(relative, record.axis_z_priority.xyz) - record.axis_y_offset.w;
    medium.height = record.extinction_phase.y * exp(-falloff * local_height);
    medium.radial = record.extinction_phase.x * pow(fade, 0.82);

    // Combine the two transmittances through their coverage, exactly as the analytic integral
    // does, then convert the combined coverage back to an extinction.
    const float height_transmittance = exp(-medium.height);
    const float radial_transmittance = exp(-medium.radial);
    const float combined =
        height_transmittance - height_transmittance * radial_transmittance + radial_transmittance;
    medium.extinction = max(0.0, -log(max(combined, 1.0e-6)));
    return medium;
}

float local_fog_phase(float g, float cos_theta) {
    g = clamp(g, -0.999, 0.999);
    const float g2 = g * g;
    const float denominator = max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4);
    return (1.0 - g2) / (4.0 * 3.14159265358979323846 * denominator * sqrt(denominator));
}
