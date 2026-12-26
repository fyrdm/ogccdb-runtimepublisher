#pragma once
// Placed 3D models over a CDB 1.3 store: the point features of the vector
// datasets that name a model (MODL), with the models they place. Picks the
// points near a camera, loads their tiles and models on worker threads and
// publishes engine-neutral instances (CDB 1.3 Vol 1 §10.7.1.1.1 Requirement
// 108; models: Vol 1 §8.4 GTModel library, §10.8 GSModel archives). Also the
// surfaces laid on the terrain: tiled 2D models (§10.8.3) and the road, rail,
// power line and water networks (§10.7.6 - §10.7.9).
#include <array>
#include <cstddef>
#include <filesystem>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ogccdb/runtime/model_mesh.hpp"
#include "ogccdb/runtime/selection.hpp"
#include "ogccdb/runtime/vector_mesh.hpp"

namespace ogccdb::runtime {

struct ModelLayerOptions {
    int worker_threads = 4;  ///< loading and decoding (texture images take most)
    /// Memory for loaded model meshes and their textures; unused ones are
    /// dropped above it.
    std::size_t mesh_budget_bytes = std::size_t{512} << 20;
    /// Largest texture side kept; a model gets textures no larger than its
    /// size on screen either.
    int max_texture_size = 1024;
};

/// What to show this frame.
struct ModelView {
    bool geospecific = true;  ///< models of GSFeature points (dataset 100)
    bool geotypical = true;   ///< models of GTFeature points (dataset 101)
    double near_distance = 0.0;      ///< metres from the camera
    double far_distance = 3000.0;
    std::size_t max_instances = 20000;  ///< the nearest ones are kept
    /// Models smaller than this on screen (bounding sphere diameter, pixels)
    /// are neither loaded nor drawn. Loaded models get the model LOD and
    /// texture size their screen size needs, finer as the camera comes closer.
    double min_pixels = 2.0;
    /// Tiled 2D models (dataset 310: runways, taxiways, aprons) laid on the terrain.
    bool tiled_2d = true;
    /// Lines and polygons of the network datasets (roads 201, railways 202,
    /// power lines 203, hydrography 204), out to `network_distance` metres. Off by default, so
    /// that programs written for 0.3.0 draw what they did.
    bool networks = false;
    double network_distance = 15000.0;
    /// Return the tiles of surfaces (tiled 2D models, networks) in range
    /// whether they are in view or not, for engines that cull by themselves and
    /// keep what they uploaded.
    bool surfaces_out_of_view = false;
    /// Light points (GSFeature airport and environmental lights), out to
    /// `light_distance` metres: they are seen much farther than models. The
    /// distance is measured along the ground from the point under the camera,
    /// not in a straight line, so the lights stay when the camera climbs and
    /// looks straight down. They fade out over the last fifth of it.
    bool lights = true;
    double light_distance = 20000.0;
    /// Lights are taken from the finest tile in range however far the camera
    /// is, so a city keeps its glow from space. Off: like models, the finer
    /// tile of a CDB level of detail only when the camera is near it, so from
    /// far away only the few lights of the coarse tiles are left.
    bool lights_full_detail = true;
    /// Lights closer together on screen than this many pixels are drawn as
    /// one light (LightInstance::weight counts them): they would overlap.
    double light_merge_pixels = 1.5;
    /// At most this many lights are drawn; if more are in view, the cell above
    /// grows until they fit.
    std::size_t max_lights = 60000;
};

/// One model to draw: `mesh` in its own frame, moved to `position` (ECEF
/// metres) and turned by `axes`, the images of its X, Y and Z axes in ECEF
/// (columns, scale and heading included).
struct ModelInstance {
    std::shared_ptr<const ModelMesh> mesh;
    Vec3d position;
    std::array<float, 9> axes{};
    float distance = 0.0f;  ///< from the camera, metres
    /// Laid on the terrain (tiled 2D models): a renderer should keep it in
    /// front of the terrain it covers, which may be drawn coarser, and draw its
    /// batches in order without depth writes: later faces (markings) lie on
    /// earlier ones (pavement).
    bool draped = false;
    /// Order of draped instances where they overlap: a higher one lies on top
    /// (water 0, railways 1, roads 2, tiled 2D models 3).
    int drape_order = 0;
    bool surface = false;  ///< a tile of tiled 2D models or of a network, not a placed model
    /// Names the placed model or tile: the same in every frame and for every
    /// level of detail of its mesh.
    std::uint64_t id = 0;
};

/// One light point to draw (CDB 1.3 Vol 1 Requirements 109, 110): a point of
/// light, not a model. Its look comes from its light type (cdb13::light_look).
struct LightInstance {
    Vec3d position;                   ///< ECEF metres
    std::array<float, 3> direction{}; ///< unit ECEF vector it shines along; zero: all round
    std::array<float, 3> up{};        ///< local up, for slope indicators
    std::array<std::uint8_t, 3> color{255, 255, 255};
    float intensity = 1.0f;
    float flash_period = 0.0f;  ///< seconds; 0 steady
    float phase = 0.0f;         ///< seconds into the flash cycle at time 0 (LPH)
    float slope_angle = 0.0f;   ///< degrees; > 0: white above, red below
    float distance = 0.0f;      ///< from the camera, metres
    /// Lights this one stands for (1: just itself). A merged light sits at the
    /// mean position of the lights it replaces; a renderer draws its dot larger
    /// by the square root of this, so the area of the lights adds up.
    float weight = 1.0f;
    float fade = 1.0f;          ///< 0..1, towards 0 at the edge of `light_distance`
};

struct ModelStats {
    std::size_t point_tiles = 0;      ///< point tiles drawn from this frame
    std::size_t points = 0;           ///< points in range this frame
    std::size_t instances = 0;        ///< models drawn
    std::size_t waiting_for_model = 0;///< in range but not loaded yet
    std::size_t meshes = 0;           ///< loaded models
    std::size_t textures = 0;         ///< textures the loaded models use
    std::size_t tiled_2d = 0;         ///< tiled 2D model tiles drawn
    std::size_t networks = 0;         ///< network tiles drawn
    std::size_t lights = 0;           ///< light points drawn (after merging)
    std::size_t lights_in_range = 0;  ///< light points in range and in view, before merging
    std::size_t queued = 0;
    std::size_t failed_total = 0;
    std::string last_error;
};

class ModelLayer {
public:
    /// Opens the CDB Version at `cdb_root` and indexes its point tiles.
    /// Throws std::runtime_error if it is not a CDB Version.
    ModelLayer(const std::filesystem::path& cdb_root, GroundHeight ground = {}, ModelLayerOptions options = {});
    ~ModelLayer();
    ModelLayer(const ModelLayer&) = delete;
    ModelLayer& operator=(const ModelLayer&) = delete;

    /// True if the store has point tiles that may place models or lights,
    /// tiled 2D models or networks.
    bool has_models() const;

    /// Takes in finished work, picks the models to draw and queues the missing
    /// tiles and models. Call once per frame from one thread. The list stays
    /// valid until the next call: draped instances first, the lowest
    /// `drape_order` first, then the others, nearest first.
    const std::vector<ModelInstance>& update(const Camera& camera, const ModelView& view);

    /// The light points picked by the last update(), in no particular order
    /// (lights add up, so drawing order does not matter).
    const std::vector<LightInstance>& lights() const;

    ModelStats stats() const;

    /// Blocks until nothing is queued or loading (for tests).
    void wait_idle() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ogccdb::runtime
