#pragma once
// The lineal and polygon features of a network dataset (RoadNetwork,
// RailRoadNetwork, PowerLineNetwork, HydrographyNetwork) turned into triangle
// meshes laid on the terrain: a ribbon per line, a patch per polygon, wires on
// posts for power lines. Pure: terrain heights come through a function.
#include <functional>
#include <optional>

#include "ogccdb/cdb13/vector.hpp"
#include "ogccdb/runtime/math.hpp"
#include "ogccdb/runtime/model_mesh.hpp"

namespace ogccdb::runtime {

/// Terrain height above the ellipsoid at a position, if known. Called from
/// worker threads.
using GroundHeight = std::function<std::optional<double>(double lat, double lon)>;

/// The mesh of one tile of a network component.
struct VectorMesh {
    ModelMesh mesh;  ///< positions and normals along the ECEF axes, metres from `anchor`
    Vec3d anchor;    ///< ECEF
};

/// Builds the mesh of `t`. The spec has no rendering rules for these features;
/// the choices are in docs/DECISIONS.md:
/// - Lines are flat ribbons WGP metres wide (CDB 1.3 Vol 1 §10.7.1.3, Width),
///   with a width per dataset where WGP is missing. Long segments and wide
///   ribbons are cut every `spacing` metres to follow the terrain.
/// - Lines of PowerLineNetwork are two wires WGP metres apart, HGT metres
///   above the terrain, with a post at each vertex.
/// - Polygons are filled, holes left open.
/// Heights follow Requirement 111 (Vol 1 §10.7.1.1.3): the terrain, plus Z if
/// the tile has Z values, or Z alone where AHGT is true.
/// One colour per dataset. A tile without lines and polygons gives an empty mesh.
VectorMesh build_vector_mesh(const cdb13::VectorTile& t, const GroundHeight& ground, double spacing);

}  // namespace ogccdb::runtime
