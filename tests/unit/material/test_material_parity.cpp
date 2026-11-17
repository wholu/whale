#include "whale/material/MaterialEval.h"
#include "whale/material/MaterialPermutation.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>

using namespace whale;
using namespace whale::material;

namespace {

Vec4 mul(const Vec4& a, const Vec4& b) {
    return Vec4{a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w};
}
Vec3 lerp3(const Vec3& a, const Vec3& b, f32 t) {
    return Vec3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}
f32 saturate(f32 value) {
    return std::clamp(value, 0.0f, 1.0f);
}

// Deterministic procedural textures shared by the graph evaluator and the uber reference.
Vec4 sample_texture(std::string_view name, Vec2 uv) {
    const f32 u = uv.x;
    const f32 v = uv.y;
    if (name == "BaseColorMap") {
        return Vec4{saturate(0.15f + 0.7f * u), saturate(0.25f + 0.55f * v),
                    saturate(0.45f + 0.35f * (u * v)), saturate(0.8f + 0.2f * u)};
    }
    if (name == "OrmMap") {
        return Vec4{saturate(0.35f + 0.4f * u), saturate(0.25f + 0.5f * v),
                    saturate(0.2f + 0.6f * u * v), 1.0f};
    }
    if (name == "EmissiveMap") {
        return Vec4{saturate(0.1f + 0.25f * u), saturate(0.2f + 0.15f * v),
                    saturate(0.35f + 0.1f * u), 1.0f};
    }
    return Vec4{1.0f, 1.0f, 1.0f, 1.0f};
}

struct FixtureParameters {
    Vec4 base_color_tint{0.9f, 0.8f, 0.7f, 1.0f};
    Vec4 emissive_tint{1.0f, 0.4f, 0.2f, 1.0f};
    Vec4 skin_tint{1.0f, 0.75f, 0.65f, 1.0f};
    f32 roughness_scale = 0.65f;
    f32 metallic_scale = 0.75f;
    f32 ao_scale = 0.5f;
    f32 skin_blend = 0.6f;
    f32 opacity_scale = 0.85f;
};

NodeId add_constant(MaterialGraph& graph, NodeId id, Vec4 value, ValueType type) {
    const NodeId node = graph.add_node(NodeKind::Constant, id);
    Node* entry = graph.find_node(node);
    entry->value = value;
    entry->value_type = type;
    return node;
}

NodeId add_scalar(MaterialGraph& graph, NodeId id, const char* name, f32 value) {
    const NodeId node = graph.add_node(NodeKind::ScalarParameter, id, name);
    graph.find_node(node)->value = Vec4{value, 0.0f, 0.0f, 0.0f};
    return node;
}

NodeId add_vector(MaterialGraph& graph, NodeId id, const char* name, Vec4 value) {
    const NodeId node = graph.add_node(NodeKind::VectorParameter, id, name);
    graph.find_node(node)->value = value;
    graph.find_node(node)->value_type = ValueType::Vector4;
    return node;
}

NodeId add_mask(MaterialGraph& graph, NodeId id, NodeId source, ComponentMask mask) {
    const NodeId node = graph.add_node(NodeKind::ComponentMask, id);
    graph.find_node(node)->mask = mask;
    graph.connect(source, node, "x");
    return node;
}

// Builds the surface half of a material the way pbr.frag composes it: base color * texture,
// metallic/roughness/AO from ORM, optional skin blend, optional emissive and opacity.
struct Fixture {
    MaterialGraph graph;
    bool skin = false;
    bool emissive = false;
    bool opacity = false;
};

Fixture build_fixture(bool skin, bool emissive, bool opacity) {
    Fixture fixture;
    fixture.skin = skin;
    fixture.emissive = emissive;
    fixture.opacity = opacity;
    MaterialGraph& graph = fixture.graph;

    const NodeId uv = graph.add_node(NodeKind::UV, 1);
    const NodeId base_texture = graph.add_node(NodeKind::TextureParameter, 2, "BaseColorMap");
    const NodeId base_sample = graph.add_node(NodeKind::TextureSample, 3);
    graph.connect(uv, base_sample, "uv");
    graph.connect(base_texture, base_sample, "texture");
    const NodeId tint = add_vector(graph, 4, "BaseColorTint", Vec4{1.0f, 1.0f, 1.0f, 1.0f});
    const NodeId base_mul = graph.add_node(NodeKind::Multiply, 5);
    graph.connect(tint, base_mul, "a");
    graph.connect(base_sample, base_mul, "b");

    NodeId base_output = base_mul;
    if (skin) {
        const NodeId skin_tint = add_vector(graph, 6, "SkinTint", Vec4{1.0f, 0.8f, 0.7f, 1.0f});
        const NodeId skin_mul = graph.add_node(NodeKind::Multiply, 7);
        graph.connect(base_mul, skin_mul, "a");
        graph.connect(skin_tint, skin_mul, "b");
        const NodeId skin_blend = add_scalar(graph, 8, "SkinBlend", 0.5f);
        const NodeId blend = graph.add_node(NodeKind::Lerp, 9);
        graph.connect(base_mul, blend, "a");
        graph.connect(skin_mul, blend, "b");
        graph.connect(skin_blend, blend, "t");
        base_output = blend;
    }
    graph.set_output(MaterialProperty::BaseColor, base_output);

    const NodeId orm_texture = graph.add_node(NodeKind::TextureParameter, 20, "OrmMap");
    const NodeId orm_sample = graph.add_node(NodeKind::TextureSample, 21);
    graph.connect(uv, orm_sample, "uv");
    graph.connect(orm_texture, orm_sample, "texture");
    const NodeId ao_channel = add_mask(graph, 22, orm_sample, ComponentMask::R);
    const NodeId roughness_channel = add_mask(graph, 23, orm_sample, ComponentMask::G);
    const NodeId metallic_channel = add_mask(graph, 24, orm_sample, ComponentMask::B);

    const NodeId roughness_scale = add_scalar(graph, 25, "RoughnessScale", 0.7f);
    const NodeId roughness_mul = graph.add_node(NodeKind::Multiply, 26);
    graph.connect(roughness_channel, roughness_mul, "a");
    graph.connect(roughness_scale, roughness_mul, "b");
    graph.set_output(MaterialProperty::Roughness, roughness_mul);

    const NodeId metallic_scale = add_scalar(graph, 27, "MetallicScale", 0.8f);
    const NodeId metallic_mul = graph.add_node(NodeKind::Multiply, 28);
    graph.connect(metallic_channel, metallic_mul, "a");
    graph.connect(metallic_scale, metallic_mul, "b");
    graph.set_output(MaterialProperty::Metallic, metallic_mul);

    // 1 + AOScale * (orm.r - 1), saturate. Matches pbr.frag: params.w * (orm.r - 1).
    const NodeId ao_minus = graph.add_node(NodeKind::Subtract, 29);
    graph.connect(ao_channel, ao_minus, "a");
    graph.connect(add_constant(graph, 30, Vec4{1.0f, 0.0f, 0.0f, 0.0f}, ValueType::Scalar), ao_minus,
                 "b");
    const NodeId ao_scale = add_scalar(graph, 31, "AOScale", 0.6f);
    const NodeId ao_mul = graph.add_node(NodeKind::Multiply, 32);
    graph.connect(ao_minus, ao_mul, "a");
    graph.connect(ao_scale, ao_mul, "b");
    const NodeId ao_add = graph.add_node(NodeKind::Add, 33);
    graph.connect(ao_mul, ao_add, "a");
    graph.connect(add_constant(graph, 34, Vec4{1.0f, 0.0f, 0.0f, 0.0f}, ValueType::Scalar), ao_add,
                 "b");
    const NodeId ao_saturate = graph.add_node(NodeKind::Saturate, 35);
    graph.connect(ao_add, ao_saturate, "x");
    graph.set_output(MaterialProperty::AmbientOcclusion, ao_saturate);

    if (emissive) {
        const NodeId emissive_texture = graph.add_node(NodeKind::TextureParameter, 40, "EmissiveMap");
        const NodeId emissive_sample = graph.add_node(NodeKind::TextureSample, 41);
        graph.connect(uv, emissive_sample, "uv");
        graph.connect(emissive_texture, emissive_sample, "texture");
        const NodeId emissive_tint =
            add_vector(graph, 42, "EmissiveTint", Vec4{1.0f, 0.5f, 0.25f, 1.0f});
        const NodeId emissive_mul = graph.add_node(NodeKind::Multiply, 43);
        graph.connect(emissive_tint, emissive_mul, "a");
        graph.connect(emissive_sample, emissive_mul, "b");
        graph.set_output(MaterialProperty::Emissive, emissive_mul);
    }

    if (opacity) {
        const NodeId alpha = add_mask(graph, 50, base_sample, ComponentMask::A);
        const NodeId opacity_scale = add_scalar(graph, 51, "OpacityScale", 0.9f);
        const NodeId opacity_mul = graph.add_node(NodeKind::Multiply, 52);
        graph.connect(alpha, opacity_mul, "a");
        graph.connect(opacity_scale, opacity_mul, "b");
        graph.set_output(MaterialProperty::Opacity, opacity_mul);
    }

    return fixture;
}

MaterialParameterValues make_values(const FixtureParameters& parameters) {
    MaterialParameterValues values;
    values.vectors["BaseColorTint"] = parameters.base_color_tint;
    values.vectors["EmissiveTint"] = parameters.emissive_tint;
    values.vectors["SkinTint"] = parameters.skin_tint;
    values.scalars["RoughnessScale"] = Vec4{parameters.roughness_scale, 0.0f, 0.0f, 0.0f};
    values.scalars["MetallicScale"] = Vec4{parameters.metallic_scale, 0.0f, 0.0f, 0.0f};
    values.scalars["AOScale"] = Vec4{parameters.ao_scale, 0.0f, 0.0f, 0.0f};
    values.scalars["SkinBlend"] = Vec4{parameters.skin_blend, 0.0f, 0.0f, 0.0f};
    values.scalars["OpacityScale"] = Vec4{parameters.opacity_scale, 0.0f, 0.0f, 0.0f};
    return values;
}

// Reference implementation of the surface half of shaders/glsl/pbr.frag, used only by tests.
MaterialSurfaceValue uber_reference(const Fixture& fixture, const FixtureParameters& parameters,
                                    const MaterialSampleInputs& inputs) {
    const Vec4 transform = inputs.uv_transform;
    const Vec2 uv{inputs.uv.x * transform.z + transform.x, inputs.uv.y * transform.w + transform.y};
    const Vec4 base_texture = sample_texture("BaseColorMap", uv);
    const Vec4 orm = sample_texture("OrmMap", uv);
    const Vec4 base = mul(parameters.base_color_tint, base_texture);

    Vec3 albedo{base.x, base.y, base.z};
    if (fixture.skin) {
        const Vec3 tinted{base.x * parameters.skin_tint.x, base.y * parameters.skin_tint.y,
                          base.z * parameters.skin_tint.z};
        albedo = lerp3(albedo, tinted, parameters.skin_blend);
    }

    MaterialSurfaceValue surface;
    surface.base_color = albedo;
    surface.metallic = saturate(parameters.metallic_scale * orm.z);
    surface.roughness = saturate(parameters.roughness_scale * orm.y);
    surface.ambient_occlusion = saturate(1.0f + parameters.ao_scale * (orm.x - 1.0f));
    surface.normal = Vec3{inputs.normal.x, inputs.normal.y, inputs.normal.z};
    const f32 normal_length = std::sqrt(surface.normal.x * surface.normal.x +
                                        surface.normal.y * surface.normal.y +
                                        surface.normal.z * surface.normal.z);
    surface.normal = Vec3{surface.normal.x / normal_length, surface.normal.y / normal_length,
                          surface.normal.z / normal_length};

    if (fixture.emissive) {
        const Vec4 emissive_texture = sample_texture("EmissiveMap", uv);
        surface.emissive = Vec3{parameters.emissive_tint.x * emissive_texture.x,
                                parameters.emissive_tint.y * emissive_texture.y,
                                parameters.emissive_tint.z * emissive_texture.z};
    } else {
        surface.emissive = Vec3{0.0f, 0.0f, 0.0f};
    }

    surface.opacity = fixture.opacity ? base.w * parameters.opacity_scale : 1.0f;
    surface.world_position_offset = Vec3{0.0f, 0.0f, 0.0f};
    return surface;
}

void expect_near(f32 actual, f32 expected, f32 epsilon = 1.0e-5f) {
    CHECK_NEAR(actual, expected, epsilon);
}

void compare(const MaterialSurfaceValue& actual, const MaterialSurfaceValue& expected,
             const char* label) {
    std::printf("    parity material: %s\n", label);
    expect_near(actual.base_color.x, expected.base_color.x);
    expect_near(actual.base_color.y, expected.base_color.y);
    expect_near(actual.base_color.z, expected.base_color.z);
    expect_near(actual.metallic, expected.metallic);
    expect_near(actual.roughness, expected.roughness);
    expect_near(actual.normal.x, expected.normal.x);
    expect_near(actual.normal.y, expected.normal.y);
    expect_near(actual.normal.z, expected.normal.z);
    expect_near(actual.emissive.x, expected.emissive.x);
    expect_near(actual.emissive.y, expected.emissive.y);
    expect_near(actual.emissive.z, expected.emissive.z);
    expect_near(actual.opacity, expected.opacity);
    expect_near(actual.ambient_occlusion, expected.ambient_occlusion);
    expect_near(actual.world_position_offset.x, expected.world_position_offset.x);
    expect_near(actual.world_position_offset.y, expected.world_position_offset.y);
    expect_near(actual.world_position_offset.z, expected.world_position_offset.z);
}

#ifdef WHALE_TEST_GLSLC
bool validate_glsl(const std::string& source, std::string& log, bool vertex_stage = false) {
    namespace fs = std::filesystem;
    static u32 counter = 0;
    const fs::path directory = test::process_temp_directory("whale_material_glsl_tests");
    std::error_code error;
    fs::create_directories(directory, error);
    const fs::path source_path =
        directory / ("material_" + std::to_string(counter++) + (vertex_stage ? ".vert" : ".frag"));
    const fs::path spirv_path = source_path.string() + ".spv";
    const fs::path log_path = source_path.string() + ".log";
    {
        std::ofstream file(source_path, std::ios::binary | std::ios::trunc);
        if (!file) {
            log = "failed to write generated shader";
            return false;
        }
        file << source;
    }
    // UCRT's system() wraps the command in quotes; a quoted executable path then confuses cmd.
    // The SDK path has no spaces in CI and on the reference machine, so leave it unquoted and
    // skip the subprocess check on installations where it would need quoting.
    const std::string executable = WHALE_TEST_GLSLC;
    if (executable.find(' ') != std::string::npos) {
        log = "glslang path contains a space; subprocess validation skipped";
        test::report_skip("material_parity_glsl", log.c_str());
        std::error_code remove_error;
        fs::remove(source_path, remove_error);
        return true;
    }
    const std::string command = executable + " -V --target-env vulkan1.2 \"" +
                                source_path.string() + "\" -o \"" + spirv_path.string() + "\" > \"" +
                                log_path.string() + "\" 2>&1";
    const int status = std::system(command.c_str());
    {
        std::ifstream file(log_path, std::ios::binary);
        log.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    std::error_code remove_error;
    fs::remove(source_path, remove_error);
    fs::remove(spirv_path, remove_error);
    fs::remove(log_path, remove_error);
    return status == 0;
}
#endif

#ifdef WHALE_TEST_DXC
bool validate_hlsl(const std::string& source, const char* profile, std::string& log) {
    namespace fs = std::filesystem;
    static u32 counter = 0;
    const fs::path directory = test::process_temp_directory("whale_material_hlsl_tests");
    std::error_code error;
    fs::create_directories(directory, error);
    const fs::path source_path = directory / ("material_" + std::to_string(counter++) + ".hlsl");
    const fs::path object_path = source_path.string() + ".dxil";
    const fs::path log_path = source_path.string() + ".log";
    {
        std::ofstream file(source_path, std::ios::binary | std::ios::trunc);
        if (!file) {
            log = "failed to write generated shader";
            return false;
        }
        file << source;
    }
    const std::string executable = WHALE_TEST_DXC;
    if (executable.find(' ') != std::string::npos) {
        log = "dxc path contains a space; subprocess validation skipped";
        test::report_skip("material_parity_hlsl", log.c_str());
        std::error_code remove_error;
        fs::remove(source_path, remove_error);
        return true;
    }
    const std::string command = executable + " -nologo -T " + profile + " -E main -Fo \"" +
                                object_path.string() + "\" \"" + source_path.string() + "\" > \"" +
                                log_path.string() + "\" 2>&1";
    const int status = std::system(command.c_str());
    {
        std::ifstream file(log_path, std::ios::binary);
        log.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    std::error_code remove_error;
    fs::remove(source_path, remove_error);
    fs::remove(object_path, remove_error);
    fs::remove(log_path, remove_error);
    return status == 0;
}
#endif

} // namespace

TEST_CASE(material_parity_matches_uber_shader_for_five_materials) {
    struct Case {
        const char* name;
        bool skin;
        bool emissive;
        bool opacity;
        u32 feature_flags;
    };
    const Case cases[] = {
        {"pbr", false, true, false, 0},
        {"toon", false, true, false, UberFlagToon | UberFlagEmissive | UberFlagOcclusion},
        {"toon_skin", true, false, false, UberFlagToon | UberFlagSkin | UberFlagOcclusion},
        {"toon_hair", false, true, false, UberFlagToon | UberFlagHair},
        {"alpha_mask", false, false, true, UberFlagToon | UberFlagAlphaMask | UberFlagNormalMap},
    };

    const FixtureParameters parameters;
    MaterialSampleInputs inputs;
    inputs.uv = Vec2{0.37f, 0.61f};
    inputs.uv_transform = Vec4{0.1f, 0.2f, 2.0f, 3.0f};
    inputs.normal = Vec3{0.3f, 0.7f, 0.2f};
    const MaterialParameterValues values = make_values(parameters);

    for (const Case& item : cases) {
        const Fixture fixture = build_fixture(item.skin, item.emissive, item.opacity);
        MaterialCompileOptions options;
        options.feature_flags = item.feature_flags;
        const MaterialCompileResult compiled = compile_material(fixture.graph, options);
        REQUIRE(compiled.success);

        CHECK(compiled.plan.permutation.feature_bits == uber_shader_permutation(item.feature_flags));
        CHECK(compiled.plan.layout.scalars.size() >= 3);
        CHECK(compiled.plan.layout.textures.size() >= 2);

        const MaterialSurfaceValue actual = evaluate_plan(compiled.plan, inputs, sample_texture, values);
        const MaterialSurfaceValue expected = uber_reference(fixture, parameters, inputs);
        compare(actual, expected, item.name);

        if (item.opacity) {
            // pbr.frag discards when base.a < alpha_cutoff; the compiled opacity must agree with
            // the same comparison for this sample.
            const Vec2 uv{inputs.uv.x * inputs.uv_transform.z + inputs.uv_transform.x,
                          inputs.uv.y * inputs.uv_transform.w + inputs.uv_transform.y};
            const f32 base_alpha = sample_texture("BaseColorMap", uv).w * parameters.opacity_scale;
            CHECK((actual.opacity < 0.5f) == (base_alpha < 0.5f));
        }

#ifdef WHALE_TEST_GLSLC
        std::string log;
        const bool valid = validate_glsl(compiled.plan.source, log);
        if (!valid) {
            std::printf("    glslang log for %s:\n%s\n", item.name, log.c_str());
        }
        CHECK(valid);
#endif
    }
}

TEST_CASE(material_parity_emitted_glsl_contains_the_uber_operations) {
    const Fixture fixture = build_fixture(true, true, false);
    const MaterialCompileResult result = compile_material(fixture.graph);
    REQUIRE(result.success);
    const std::string& source = result.plan.source;
    CHECK(source.find("texture(t_BaseColorMap_") != std::string::npos);
    CHECK(source.find("texture(t_OrmMap_") != std::string::npos);
    CHECK(source.find("mix(") != std::string::npos);
    CHECK(source.find("clamp(") != std::string::npos);
    CHECK(source.find("s.base_color") != std::string::npos);
    CHECK(source.find("s.roughness") != std::string::npos);
    CHECK(source.find("s.ambient_occlusion") != std::string::npos);
}

TEST_CASE(material_parity_hlsl_matches_the_glsl_plan_shape) {
    const Fixture fixture = build_fixture(false, true, false);
    MaterialCompileOptions options;
    options.target = MaterialTarget::Hlsl;
    const MaterialCompileResult result = compile_material(fixture.graph, options);
    REQUIRE(result.success);
    CHECK(result.plan.instructions.size() >= 10);
    CHECK(result.plan.source.find("Texture2D<float4> t_BaseColorMap_") != std::string::npos);
    CHECK(result.plan.source.find(".Sample(") != std::string::npos);
    CHECK(result.plan.source.find("s.base_color") != std::string::npos);

#ifdef WHALE_TEST_DXC
    std::string log;
    const bool fragment_valid = validate_hlsl(result.plan.source, "ps_6_0", log);
    if (!fragment_valid) {
        std::printf("    dxc log:\n%s\n", log.c_str());
    }
    CHECK(fragment_valid);

    MaterialCompileOptions vertex_options = options;
    vertex_options.stage = MaterialStage::Vertex;
    const MaterialCompileResult vertex = compile_material(fixture.graph, vertex_options);
    REQUIRE(vertex.success);
    std::string vertex_log;
    const bool vertex_valid = validate_hlsl(vertex.plan.source, "vs_6_0", vertex_log);
    if (!vertex_valid) {
        std::printf("    dxc vertex log:\n%s\n", vertex_log.c_str());
    }
    CHECK(vertex_valid);
#endif

#ifdef WHALE_TEST_GLSLC
    MaterialCompileOptions vertex_glsl_options;
    vertex_glsl_options.stage = MaterialStage::Vertex;
    const MaterialCompileResult vertex_glsl = compile_material(fixture.graph, vertex_glsl_options);
    REQUIRE(vertex_glsl.success);
    std::string vertex_glsl_log;
    const bool vertex_glsl_valid = validate_glsl(vertex_glsl.plan.source, vertex_glsl_log, true);
    if (!vertex_glsl_valid) {
        std::printf("    glslang vertex log:\n%s\n", vertex_glsl_log.c_str());
    }
    CHECK(vertex_glsl_valid);
#endif
}
