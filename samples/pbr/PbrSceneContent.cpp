#include "PbrSceneContent.h"

namespace whale::pbr_sample {

void append_colored_boxes(SceneBuilder& builder, const MaterialContext& material_context,
                          const ContentTextures& textures, renderer::Mesh& mesh,
                          const std::vector<renderer::MeshVertex>& vertices,
                          const std::vector<u32>& indices,
                          const std::vector<renderer::Submesh>& submeshes,
                          const std::vector<ColoredBox>& boxes, std::vector<DrawItem>& items,
                          const StrataFactory& strata) {
    for (const ColoredBox& box : boxes) {
        renderer::MaterialUniforms uniforms;
        uniforms.model = Mat4::translation(box.position);
        uniforms.normal_matrix = renderer::normal_matrix(uniforms.model);
        uniforms.base_color = Vec4(box.color, 1.0f);
        uniforms.params = {0.0f, 0.55f, 1.0f, 1.0f};
        uniforms.flags = renderer::MaterialFlagOcclusion;

        renderer::MaterialTextures material_textures;
        material_textures.base_color = textures.white_srgb;
        material_textures.normal = textures.flat_normal;
        material_textures.orm = textures.default_orm;
        material_textures.emissive = textures.black_emissive;
        if (auto* material = builder.add_material(material_context, uniforms, material_textures, false)) {
            DrawItem item;
            item.mesh = &mesh;
            item.submesh = 0;
            item.material = material;
            item.double_sided = false;
            item.alpha_mask = false;
            item.cast_shadow = true;
            item.receive_shadow = true;
            item.bounds = AABB::from_center_extents(box.position, {0.6f, 0.6f, 0.6f});
            items.push_back(item);
            items.back().model = uniforms.model;
            if (strata) {
                items.back().strata = strata(vertices, indices, submeshes);
            }
        }
    }
}

} // namespace whale::pbr_sample
