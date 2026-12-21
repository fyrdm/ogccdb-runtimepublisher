#pragma once
// A CDB OpenFlight model turned into one triangle mesh a renderer can draw:
// positions in the model frame (X east, Y north, Z up, metres), flat normals
// and a colour per vertex. Pure: no I/O.
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ogccdb/openflight/openflight.hpp"

namespace ogccdb::runtime {

struct ModelMesh {
    std::vector<float> positions;       ///< x, y, z per vertex
    std::vector<float> normals;         ///< unit normal per vertex
    std::vector<std::uint8_t> colors;   ///< r, g, b, a per vertex
    std::vector<std::uint32_t> indices; ///< triangles
    float radius = 0.0f;                ///< furthest vertex from the origin
    int textured_faces = 0;             ///< faces that name a texture (drawn without it for now)

    std::size_t memory_bytes() const {
        return sizeof(*this) + (positions.size() + normals.size()) * sizeof(float) + colors.size() +
               indices.size() * sizeof(std::uint32_t);
    }
};

/// Loads the file an External Reference node names (path as written in the
/// node, relative to the referring file); nullopt if it cannot be read.
using ExternalLoader = std::function<std::optional<openflight::Model>(const std::string& path)>;

/// Mesh of `model` at its finest level of detail: where sibling LOD nodes
/// stand for the same thing, only the one that is shown closest is used.
/// Node matrices are applied (CDB 1.3 Vol 6 §6.3.1.2). External references
/// are followed through `load` (at most 4 levels deep; none without it).
/// Faces keep their colour; transparent ones (> 90 %) are left out. Faces
/// with more than 3 vertices become fans. Never throws for odd content: a
/// model with nothing to draw gives an empty mesh.
ModelMesh build_model_mesh(const openflight::Model& model, const ExternalLoader& load = {});

}  // namespace ogccdb::runtime
