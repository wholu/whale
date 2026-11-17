#pragma once

#include "whale/navigation/NavMeshTypes.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::navigation {

class Crowd;

// Recast/Detour-backed navigation mesh. The implementation type is hidden so
// no Detour header reaches engine or gameplay code.
//
// Instances are move-only. Query methods use one internal dtNavMeshQuery and
// are therefore not thread-safe; build one NavMesh per simulation and query it
// from the owning thread. Building is deterministic: the same triangle soup,
// winding, settings, and off-mesh links produce byte-identical navmesh data.
//
// A build with `tile_size > 0` produces a tiled navmesh. All built tiles start
// loaded and may be unloaded/loaded by grid position for streaming. Queries
// only see loaded tiles, so a corridor across an unloaded tile becomes a
// partial path.
class NavMesh {
public:
    NavMesh();
    ~NavMesh();

    NavMesh(NavMesh&&) noexcept;
    NavMesh& operator=(NavMesh&&) noexcept;

    NavMesh(const NavMesh&) = delete;
    NavMesh& operator=(const NavMesh&) = delete;

    // Builds a navmesh from an indexed triangle soup. Triangles must be wound
    // counter-clockwise when viewed from the walkable side. Returns an invalid
    // mesh and fills `error` on failure.
    //
    // `out` is an optional, additive diagnostic sink: when non-null, tiled builds
    // append one LinkSpanDiagnostic per link that spans more than a 2x2 tile
    // block. It has no effect on tile bytes, content_hash, or serialization; the
    // default null keeps the historic path exactly.
    [[nodiscard]] static NavMesh build(std::span<const Vec3> positions, std::span<const u32> indices,
                                       const NavMeshBuildSettings& settings = {},
                                       std::string* error = nullptr,
                                       std::vector<LinkSpanDiagnostic>* out = nullptr);

    // Same as above plus off-mesh jump/teleport connections.
    [[nodiscard]] static NavMesh build(std::span<const Vec3> positions, std::span<const u32> indices,
                                       std::span<const NavOffMeshLink> offmesh_links,
                                       const NavMeshBuildSettings& settings = {},
                                       std::string* error = nullptr,
                                       std::vector<LinkSpanDiagnostic>* out = nullptr);

    // Versioned binary asset. Reading validates the magic, version, sizes, and
    // content hash before exposing a mesh. Version 2 assets carry all tiles;
    // version 1 single-tile assets are still accepted.
    [[nodiscard]] static NavMesh deserialize(std::span<const u8> bytes, std::string* error = nullptr);
    [[nodiscard]] Array<u8> serialize() const;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] u64 content_hash() const noexcept;

    [[nodiscard]] const NavMeshBuildSettings& settings() const noexcept;
    [[nodiscard]] NavMeshBounds bounds() const noexcept;

    // Tiling and streaming. Tile coordinates are derived from the build origin
    // and the effective (cell-aligned) tile size. Single-tile meshes report one
    // tile at (0, 0). Loading a tile also reconnects Detour links with loaded
    // neighbours; unloading one disconnects those links and frees its runtime
    // data (the pristine tile bytes remain available for a later load).
    [[nodiscard]] u32 tile_count() const noexcept;
    [[nodiscard]] u32 loaded_tile_count() const noexcept;
    [[nodiscard]] bool tile_info(u32 index, NavTileInfo& out) const;
    [[nodiscard]] bool tile_loaded(int x, int y) const;
    [[nodiscard]] bool set_tile_loaded(int x, int y, bool loaded);
    [[nodiscard]] bool load_tile_at(const Vec3& position);
    [[nodiscard]] bool unload_tile_at(const Vec3& position);
    [[nodiscard]] u32 load_tiles_near(const Vec3& position, f32 radius);
    [[nodiscard]] u32 unload_tiles_far(const Vec3& position, f32 radius);

    [[nodiscard]] NavClosestPoint closest_point(const Vec3& position, f32 search_extents = 2.0f,
                                                const NavQueryFilter* filter = nullptr) const;
    [[nodiscard]] NavPath find_path(const Vec3& start, const Vec3& end,
                                    const NavPathQuerySettings& settings = {}) const;
    // Opt-in pathfinding observer,
    // ). One slot per mesh; registration returns false when a null
    // pointer is passed or another observer is already registered. Registration
    // is const because the real hosts hold a `const NavMesh*`. Unregistering
    // stops events on later calls, and re-registering resumes them. The latch
    // prevents observer callbacks from recursively re-entering the funnel.
    [[nodiscard]] bool register_observer(NavPathfindingObserver* observer,
                                         NavPathObserverOptions options = {}) const noexcept;
    // Passing nullptr removes whichever observer is registered; a non-null
    // pointer only removes itself, so one host cannot silently drop another's.
    void unregister_observer(NavPathfindingObserver* observer = nullptr) const noexcept;

    [[nodiscard]] NavRaycastHit raycast(const Vec3& start, const Vec3& end, f32 search_extents = 2.0f,
                                        const NavQueryFilter* filter = nullptr) const;
    [[nodiscard]] NavRandomPoint random_point(u32* seed, const NavQueryFilter* filter = nullptr) const;
    [[nodiscard]] bool poly_height(const Vec3& position, f32& out_height, f32 search_extents = 2.0f,
                                   const NavQueryFilter* filter = nullptr) const;

    // Polygon outlines in world space, useful for debug rendering. Tiles that
    // are currently unloaded contribute nothing; off-mesh connections are
    // skipped because they are not ground polygons.
    void collect_edges(Array<NavMeshEdge>& out) const;

private:
    friend class Crowd;

    // Detour mesh handle for Crowd. Null when the mesh is invalid. Returned as
    // void* so the Detour types stay out of this header.
    [[nodiscard]] void* detour_mesh() const noexcept;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::navigation
