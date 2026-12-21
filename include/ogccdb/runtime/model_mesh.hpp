#pragma once
// A CDB OpenFlight model turned into one triangle mesh a renderer can draw:
// positions in the model frame (X east, Y north, Z up, metres), flat normals,
// a colour and texture coordinates per vertex, and the triangles grouped by
// texture. Pure: files come through the loaders given.
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <memory>

#include "ogccdb/openflight/openflight.hpp"
#include "ogccdb/openflight/rgb_image.hpp"

namespace ogccdb::runtime {

/// A texture image, rows bottom to top (row 0 is v = 0), RGBA.
using MeshTexture = openflight::RgbImage;

/// A run of `indices` drawn with one texture.
struct MeshBatch {
    std::uint32_t first = 0;  ///< first index
    std::uint32_t count = 0;  ///< number of indices
    int texture = -1;         ///< index into ModelMesh::textures, -1 for none
};

struct ModelMesh {
    std::vector<float> positions;       ///< x, y, z per vertex
    std::vector<float> normals;         ///< unit normal per vertex
    std::vector<std::uint8_t> colors;   ///< r, g, b, a per vertex
    std::vector<float> uvs;             ///< u, v per vertex (0, 0 without a texture)
    std::vector<std::uint32_t> indices; ///< triangles
    std::vector<MeshBatch> batches;     ///< all of `indices`, grouped by texture
    /// Textures the batches use; shared between meshes that use the same file.
    std::vector<std::shared_ptr<const MeshTexture>> textures;
    float radius = 0.0f;                ///< furthest vertex from the origin
    int textured_faces = 0;             ///< faces that name a texture
    int missing_textures = 0;           ///< palette textures that could not be loaded

    /// Bytes of the mesh itself; shared textures are not counted.
    std::size_t memory_bytes() const {
        return sizeof(*this) + (positions.size() + normals.size() + uvs.size()) * sizeof(float) + colors.size() +
               indices.size() * sizeof(std::uint32_t) + batches.size() * sizeof(MeshBatch);
    }
};

/// Loads the file an External Reference node names; nullopt if it cannot be
/// read. The path is relative to the folder of the top model file ('/'
/// separators): the node's path for a reference in that file, joined to the
/// referring file's folder for references further down.
using ExternalLoader = std::function<std::optional<openflight::Model>(const std::string& path)>;

/// Loads a texture a palette names, the path relative to the folder of the
/// top model file like ExternalLoader's; nullptr if it cannot be loaded.
using TextureLoader = std::function<std::shared_ptr<const MeshTexture>(const std::string& path)>;

/// Mesh of `model` at one level of detail: of sibling LOD nodes only one is
/// used. With `max_significant_size` > 0 it is the coarsest whose
/// Significant Size is at most that many metres (details smaller than about a
/// pixel are dropped, CDB 1.3 Vol 6 §6.8.3), or the finest if none is; with 0,
/// or without Significant Sizes, the one shown closest (smallest switch-out).
/// Node matrices are applied (CDB 1.3 Vol 6 §6.3.1.2). External references
/// are followed through `load` (at most 4 levels deep; none without it).
/// Textures come through `textures` (CDB 1.3 Vol 6 §6.13.4: palette paths are
/// relative to the model file). Colours: a textured face is white unless it
/// carries a colour that is not black or white, which then tints it; vertex
/// colours are used in light modes 1 and 3 (Vol 6 Annex B, Face Record).
/// Faces without a usable colour (none, or black; white where the texture
/// is missing) get a neutral wall colour. Transparent faces (> 90 %) and hidden
/// ones are left out. Faces with more than 3 vertices become fans. Never
/// throws for odd content: a model with nothing to draw gives an empty mesh.
///
/// With `bake_textures`, textured faces take their texture's average colour
/// instead (one batch, no textures): for models only a few pixels wide.
///
/// Batches group faces by texture, unless `keep_face_order`: then they follow
/// the faces' relative priority, and their order in the file within one
/// priority, for coplanar layers drawn in that order (markings on a runway;
/// CDB 1.3 Vol 6 Annex B, Face Record).
ModelMesh build_model_mesh(const openflight::Model& model, const ExternalLoader& load = {},
                           const TextureLoader& textures = {}, double max_significant_size = 0.0,
                           bool bake_textures = false, bool keep_face_order = false);

}  // namespace ogccdb::runtime
