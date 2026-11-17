#include "PhysicsWorldImpl.h"

#ifdef JPH_DEBUG_RENDERER
#include <Jolt/Physics/Body/BodyManager.h>
#include <Jolt/Renderer/DebugRenderer.h>
#endif

#include <unordered_map>

namespace whale::physics {

namespace {

constexpr u32 kCharacterColor = 0x40FF40FFu;
constexpr u32 kGroundNormalColor = 0xFFC040FFu;
constexpr u32 kVelocityColor = 0x40C0FFFFu;

#ifdef JPH_DEBUG_RENDERER
[[nodiscard]] Vec3 to_whale(JPH::RVec3Arg value) {
    return {static_cast<f32>(value.GetX()), static_cast<f32>(value.GetY()), static_cast<f32>(value.GetZ())};
}

struct WireBatchData {
    JPH::Array<JPH::Float3> vertices;
    JPH::Array<JPH::uint32> indices;
};

class WireBatch final : public JPH::RefTargetVirtual, public JPH::RefTarget<WireBatch> {
public:
    void AddRef() override { JPH::RefTarget<WireBatch>::AddRef(); }
    void Release() override { JPH::RefTarget<WireBatch>::Release(); }
};

// Bridges Jolt's debug renderer to the neutral line list owned by whale.
// Jolt's primitives are drawn through triangle batches, so wireframe output
// expands each triangle into three line segments.
class LineDebugRenderer final : public JPH::DebugRenderer {
public:
    explicit LineDebugRenderer(DebugLineList& lines) : lines_(lines) { Initialize(); }

    void DrawLine(JPH::RVec3Arg from, JPH::RVec3Arg to, JPH::ColorArg color) override {
        lines_.add_line(to_whale(from), to_whale(to), color.mU32);
    }

    void DrawTriangle(JPH::RVec3Arg v1, JPH::RVec3Arg v2, JPH::RVec3Arg v3, JPH::ColorArg color,
                      ECastShadow) override {
        DrawLine(v1, v2, color);
        DrawLine(v2, v3, color);
        DrawLine(v3, v1, color);
    }

    Batch CreateTriangleBatch(const Triangle* triangles, int triangle_count) override {
        WireBatchData data;
        if (triangles != nullptr && triangle_count > 0) {
            data.vertices.reserve(static_cast<usize>(triangle_count) * 3u);
            data.indices.reserve(static_cast<usize>(triangle_count) * 3u);
            for (int triangle = 0; triangle < triangle_count; ++triangle) {
                for (int vertex = 0; vertex < 3; ++vertex) {
                    data.vertices.push_back(triangles[triangle].mV[vertex].mPosition);
                    data.indices.push_back(static_cast<JPH::uint32>(data.vertices.size() - 1));
                }
            }
        }
        return make_batch(std::move(data));
    }

    Batch CreateTriangleBatch(const Vertex* vertices, int vertex_count, const JPH::uint32* indices,
                              int index_count) override {
        WireBatchData data;
        if (vertices != nullptr && vertex_count > 0) {
            data.vertices.reserve(static_cast<usize>(vertex_count));
            for (int vertex = 0; vertex < vertex_count; ++vertex) {
                data.vertices.push_back(vertices[vertex].mPosition);
            }
            if (indices != nullptr && index_count > 0) {
                data.indices.reserve(static_cast<usize>(index_count));
                for (int index = 0; index < index_count; ++index) {
                    data.indices.push_back(indices[index]);
                }
            } else {
                data.indices.reserve(static_cast<usize>(vertex_count));
                for (int index = 0; index < vertex_count; ++index) {
                    data.indices.push_back(static_cast<JPH::uint32>(index));
                }
            }
        }
        return make_batch(std::move(data));
    }

    void DrawGeometry(JPH::RMat44Arg model_matrix, const JPH::AABox&, float, JPH::ColorArg model_color,
                      const GeometryRef& geometry, ECullMode, ECastShadow, EDrawMode) override {
        if (geometry == nullptr || geometry->mLODs.empty()) {
            return;
        }
        const JPH::RefTargetVirtual* key = geometry->mLODs.front().mTriangleBatch.GetPtr();
        const auto found = batches_.find(key);
        if (found == batches_.end()) {
            return;
        }

        const WireBatchData& data = found->second;
        for (usize index = 0; index + 2 < data.indices.size(); index += 3) {
            const JPH::Float3& a = data.vertices[data.indices[index]];
            const JPH::Float3& b = data.vertices[data.indices[index + 1]];
            const JPH::Float3& c = data.vertices[data.indices[index + 2]];
            const JPH::RVec3 p0 = model_matrix * JPH::Vec3(a.x, a.y, a.z);
            const JPH::RVec3 p1 = model_matrix * JPH::Vec3(b.x, b.y, b.z);
            const JPH::RVec3 p2 = model_matrix * JPH::Vec3(c.x, c.y, c.z);
            lines_.add_line(to_whale(p0), to_whale(p1), model_color.mU32);
            lines_.add_line(to_whale(p1), to_whale(p2), model_color.mU32);
            lines_.add_line(to_whale(p2), to_whale(p0), model_color.mU32);
        }
    }

    void DrawText3D(JPH::RVec3Arg, const JPH::string_view&, JPH::ColorArg, float) override {}

private:
    [[nodiscard]] Batch make_batch(WireBatchData&& data) {
        auto* batch = new WireBatch();
        batches_.emplace(batch, std::move(data));
        return Batch(batch);
    }

    DebugLineList& lines_;
    std::unordered_map<const JPH::RefTargetVirtual*, WireBatchData> batches_;
};
#endif

} // namespace

void PhysicsWorld::debug_draw(DebugLineList& out_lines, const DebugDrawOptions& options) {
    Impl& impl = *impl_;

#ifdef JPH_DEBUG_RENDERER
    if (options.bodies) {
        LineDebugRenderer renderer(out_lines);
        JPH::BodyManager::DrawSettings settings;
        settings.mDrawShape = true;
        settings.mDrawShapeWireframe = true;
        settings.mDrawShapeColor = JPH::BodyManager::EShapeColor::MotionTypeColor;
        settings.mDrawBoundingBox = options.bounds;
        settings.mDrawVelocity = options.velocity;
        impl.system.DrawBodies(settings, &renderer);
        impl.system.DrawConstraints(&renderer);
    }
#else
    (void)options;
#endif

    if (!options.characters) {
        return;
    }

    for (const CharacterSlot& slot : impl.character_slots) {
        if (!slot.alive || slot.character == nullptr) {
            continue;
        }

        const Vec3 feet = detail::from_jolt(slot.character->GetPosition());
        const Vec3 up = detail::from_jolt(slot.character->GetUp());
        const f32 height = 2.0f * (slot.desc.half_height + slot.desc.radius);
        out_lines.add_line(feet, feet + up * height, kCharacterColor);

        const Vec3 ground = detail::from_jolt(slot.character->GetGroundNormal());
        out_lines.add_line(feet + Vec3{0.0f, 0.02f, 0.0f}, feet + Vec3{0.0f, 0.02f, 0.0f} + ground * 0.5f,
                           kGroundNormalColor);

        const Vec3 velocity = detail::from_jolt(slot.character->GetLinearVelocity());
        out_lines.add_line(feet + up * (height * 0.5f),
                           feet + up * (height * 0.5f) + velocity * 0.2f, kVelocityColor);
    }
}

} // namespace whale::physics
