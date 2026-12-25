#include "ogccdb/runtime/ogccdb_runtime.h"

#include <cpl_conv.h>

#include <cstddef>
#include <exception>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "ogccdb/runtime/geodesy.hpp"
#include "ogccdb/runtime/models.hpp"
#include "ogccdb/runtime/terrain.hpp"

using namespace ogccdb::runtime;

struct ogccdb_rt_terrain {
    std::string root;
    std::shared_ptr<Terrain> terrain;  // shared with the models that stand on it
    const std::vector<DrawTile>* draw = nullptr;
};

namespace {

// Numbers for shared objects, never used twice. The weak pointer keeps the
// address of a dropped object from being handed to a new one while its number
// is still listed.
template <class T>
class Ids {
public:
    std::uint64_t of(const std::shared_ptr<const T>& p) {
        Entry& e = entries_[p.get()];
        if (e.id == 0) e = {p, ++last_};
        return e.id;
    }
    void drop_expired() {
        for (auto it = entries_.begin(); it != entries_.end();)
            it = it->second.object.expired() ? entries_.erase(it) : std::next(it);
    }

private:
    struct Entry {
        std::weak_ptr<const T> object;
        std::uint64_t id = 0;
    };
    std::unordered_map<const T*, Entry> entries_;
    std::uint64_t last_ = 0;
};

}  // namespace

struct ogccdb_rt_models {
    std::shared_ptr<Terrain> terrain;
    std::unique_ptr<ModelLayer> layer;
    const std::vector<ModelInstance>* draw = nullptr;
    mutable Ids<ModelMesh> mesh_ids;
    Ids<MeshTexture> texture_ids;
    std::uint64_t frame = 0;
};

namespace {
thread_local std::string g_last_error;

void set_error(const char* what) { g_last_error = what ? what : "unknown error"; }

Vec3d vec(const double v[3]) { return {v[0], v[1], v[2]}; }

Camera camera_of(const ogccdb_rt_camera& c) {
    Camera cam;
    cam.position = vec(c.position);
    cam.direction = vec(c.direction);
    cam.up = vec(c.up);
    cam.fov_y = c.fov_y;
    cam.aspect = c.aspect;
    cam.viewport_height = c.viewport_height;
    cam.near_plane = c.near_plane;
    cam.far_plane = c.far_plane;
    return cam;
}

const ModelInstance* instance_of(const ogccdb_rt_models* m, int i) {
    if (!m || !m->draw || i < 0 || static_cast<std::size_t>(i) >= m->draw->size()) return nullptr;
    return &(*m->draw)[static_cast<std::size_t>(i)];
}

// The C batches are read straight from the mesh.
static_assert(std::is_standard_layout_v<MeshBatch> && sizeof(MeshBatch) == sizeof(ogccdb_rt_batch) &&
              offsetof(MeshBatch, first) == offsetof(ogccdb_rt_batch, first_index) &&
              offsetof(MeshBatch, count) == offsetof(ogccdb_rt_batch, index_count) &&
              offsetof(MeshBatch, texture) == offsetof(ogccdb_rt_batch, texture));
}  // namespace

extern "C" {

void ogccdb_rt_default_options(ogccdb_rt_options* o) {
    if (!o) return;
    const TerrainOptions d;
    o->mesh_resolution = d.mesh.resolution;
    o->max_screen_error = d.selection.max_screen_error;
    o->max_lod = d.selection.max_lod;
    o->extra_lods = d.selection.extra_lods;
    o->worker_threads = d.worker_threads;
    o->tile_budget_bytes = d.tile_budget_bytes;
    o->source_budget_bytes = d.source_budget_bytes;
    o->imagery_selector1 = d.imagery.selector1;
    o->imagery_selector2 = d.imagery.selector2;
}

ogccdb_rt_terrain* ogccdb_rt_open(const char* cdb_root, const ogccdb_rt_options* options) {
    g_last_error.clear();
    if (!cdb_root) {
        set_error("ogccdb_rt_open: cdb_root is NULL");
        return nullptr;
    }
    try {
        TerrainOptions o;
        if (options) {
            o.mesh.resolution = options->mesh_resolution;
            o.selection.max_screen_error = options->max_screen_error;
            o.selection.max_lod = options->max_lod;
            o.selection.extra_lods = options->extra_lods;
            o.worker_threads = options->worker_threads;
            o.tile_budget_bytes = static_cast<std::size_t>(options->tile_budget_bytes);
            o.source_budget_bytes = static_cast<std::size_t>(options->source_budget_bytes);
            o.imagery = {options->imagery_selector1, options->imagery_selector2};
        }
        auto t = std::make_unique<ogccdb_rt_terrain>();
        t->terrain = std::make_shared<Terrain>(cdb_root, o);
        t->root = cdb_root;
        return t.release();
    } catch (const std::exception& e) {
        set_error(e.what());
    } catch (...) {
        set_error(nullptr);
    }
    return nullptr;
}

void ogccdb_rt_close(ogccdb_rt_terrain* t) { delete t; }

const char* ogccdb_rt_last_error(void) { return g_last_error.c_str(); }

int ogccdb_rt_update(ogccdb_rt_terrain* t, const ogccdb_rt_camera* c) {
    if (!t || !c) {
        set_error("ogccdb_rt_update: NULL argument");
        return -1;
    }
    try {
        t->draw = &t->terrain->update(camera_of(*c));
        return static_cast<int>(t->draw->size());
    } catch (const std::exception& e) {
        set_error(e.what());
    } catch (...) {
        set_error(nullptr);
    }
    return -1;
}

int ogccdb_rt_get_tile(const ogccdb_rt_terrain* t, int i, ogccdb_rt_tile* out) {
    if (!t || !out || !t->draw || i < 0 || static_cast<std::size_t>(i) >= t->draw->size()) return -1;
    const DrawTile& d = (*t->draw)[static_cast<std::size_t>(i)];
    const TerrainMesh& m = d.data->mesh;
    out->geocell_lat = d.tile.geocell.lat;
    out->geocell_lon = d.tile.geocell.lon;
    out->lod = d.tile.lod;
    out->u = d.tile.u;
    out->r = d.tile.r;
    out->center[0] = m.center.x;
    out->center[1] = m.center.y;
    out->center[2] = m.center.z;
    out->up[0] = static_cast<float>(m.up.x);
    out->up[1] = static_cast<float>(m.up.y);
    out->up[2] = static_cast<float>(m.up.z);
    out->min_height = m.min_height;
    out->max_height = m.max_height;
    out->vertex_count = static_cast<int>(m.vertex_count());
    out->positions = m.positions.data();
    out->normals = m.normals.data();
    out->uvs = m.uvs.data();
    out->heights = m.heights.data();
    out->index_count = static_cast<int>(m.indices.size());
    out->indices = m.indices.data();
    const Image& img = d.data->image;
    out->image_width = img.width;
    out->image_height = img.height;
    out->image_rgb = img.empty() ? nullptr : img.rgb.data();
    return 0;
}

void ogccdb_rt_get_stats(const ogccdb_rt_terrain* t, ogccdb_rt_stats* out) {
    if (!t || !out) return;
    const TerrainStats s = t->terrain->stats();
    out->frame = s.frame;
    out->drawn = s.drawn;
    out->queued = s.queued;
    out->loading = s.loading;
    out->resident = s.resident;
    out->tile_bytes = s.tile_bytes;
    out->source_bytes = s.source_bytes;
    out->loaded_total = s.loaded_total;
    out->failed_total = s.failed_total;
}

void ogccdb_rt_wait_idle(const ogccdb_rt_terrain* t) {
    if (t) t->terrain->wait_idle();
}

void ogccdb_rt_set_option(const char* key, const char* value) {
    if (key) CPLSetConfigOption(key, value);
}

int ogccdb_rt_extent(const ogccdb_rt_terrain* t, double* south, double* west, double* north, double* east) {
    if (!t) return -1;
    const auto e = t->terrain->index().extent();
    if (!e) return -1;
    if (south) *south = e->south;
    if (west) *west = e->west;
    if (north) *north = e->north;
    if (east) *east = e->east;
    return 0;
}

void ogccdb_rt_default_model_options(ogccdb_rt_model_options* o) {
    if (!o) return;
    const ModelLayerOptions d;
    o->worker_threads = d.worker_threads;
    o->mesh_budget_bytes = d.mesh_budget_bytes;
    o->max_texture_size = d.max_texture_size;
}

void ogccdb_rt_default_model_view(ogccdb_rt_model_view* v) {
    if (!v) return;
    const ModelView d;
    v->geospecific = d.geospecific;
    v->geotypical = d.geotypical;
    v->tiled_2d = d.tiled_2d;
    v->networks = 1;  // off in ModelView only for programs older than networks
    v->near_distance = d.near_distance;
    v->far_distance = d.far_distance;
    v->network_distance = d.network_distance;
    v->max_instances = static_cast<int>(d.max_instances);
    v->min_pixels = d.min_pixels;
}

ogccdb_rt_models* ogccdb_rt_models_open(const ogccdb_rt_terrain* terrain, const ogccdb_rt_model_options* options) {
    g_last_error.clear();
    if (!terrain) {
        set_error("ogccdb_rt_models_open: terrain is NULL");
        return nullptr;
    }
    try {
        ModelLayerOptions o;
        if (options) {
            o.worker_threads = options->worker_threads;
            o.mesh_budget_bytes = static_cast<std::size_t>(options->mesh_budget_bytes);
            o.max_texture_size = options->max_texture_size;
        }
        auto m = std::make_unique<ogccdb_rt_models>();
        m->terrain = terrain->terrain;
        const Terrain* heights = m->terrain.get();  // outlives the layer: declared before it
        m->layer = std::make_unique<ModelLayer>(
            terrain->root, [heights](double lat, double lon) { return heights->ground_height(lat, lon); }, o);
        return m.release();
    } catch (const std::exception& e) {
        set_error(e.what());
    } catch (...) {
        set_error(nullptr);
    }
    return nullptr;
}

void ogccdb_rt_models_close(ogccdb_rt_models* m) { delete m; }

int ogccdb_rt_models_any(const ogccdb_rt_models* m) { return m && m->layer->has_models() ? 1 : 0; }

int ogccdb_rt_models_update(ogccdb_rt_models* m, const ogccdb_rt_camera* c, const ogccdb_rt_model_view* view) {
    if (!m || !c) {
        set_error("ogccdb_rt_models_update: NULL argument");
        return -1;
    }
    try {
        ModelView v;
        v.lights = false;  // not in the C API
        v.surfaces_out_of_view = true;
        v.networks = true;
        if (view) {
            v.geospecific = view->geospecific != 0;
            v.geotypical = view->geotypical != 0;
            v.tiled_2d = view->tiled_2d != 0;
            v.networks = view->networks != 0;
            v.near_distance = view->near_distance;
            v.far_distance = view->far_distance;
            v.network_distance = view->network_distance;
            v.max_instances = static_cast<std::size_t>(view->max_instances < 0 ? 0 : view->max_instances);
            v.min_pixels = view->min_pixels;
        }
        if (++m->frame % 256 == 0) {
            m->mesh_ids.drop_expired();
            m->texture_ids.drop_expired();
        }
        m->draw = &m->layer->update(camera_of(*c), v);
        return static_cast<int>(m->draw->size());
    } catch (const std::exception& e) {
        set_error(e.what());
    } catch (...) {
        set_error(nullptr);
    }
    m->draw = nullptr;
    return -1;
}

int ogccdb_rt_models_get_instance(const ogccdb_rt_models* m, int i, ogccdb_rt_instance* out) {
    const ModelInstance* inst = instance_of(m, i);
    if (!inst || !out) return -1;
    out->id = inst->id;
    out->mesh_id = m->mesh_ids.of(inst->mesh);
    out->position[0] = inst->position.x;
    out->position[1] = inst->position.y;
    out->position[2] = inst->position.z;
    for (std::size_t k = 0; k < 9; ++k) out->axes[k] = inst->axes[k];
    out->distance = inst->distance;
    out->draped = inst->draped ? 1 + inst->drape_order : 0;
    out->surface = inst->surface;
    return 0;
}

int ogccdb_rt_models_get_mesh(ogccdb_rt_models* m, int i, ogccdb_rt_mesh* out) {
    const ModelInstance* inst = instance_of(m, i);
    if (!inst || !out) return -1;
    const ModelMesh& mesh = *inst->mesh;
    out->id = m->mesh_ids.of(inst->mesh);
    out->vertex_count = static_cast<int>(mesh.positions.size() / 3);
    out->positions = mesh.positions.data();
    out->normals = mesh.normals.data();
    out->colors = mesh.colors.data();
    out->uvs = mesh.uvs.data();
    out->index_count = static_cast<int>(mesh.indices.size());
    out->indices = mesh.indices.data();
    out->batch_count = static_cast<int>(mesh.batches.size());
    out->batches = reinterpret_cast<const ogccdb_rt_batch*>(mesh.batches.data());
    out->texture_count = static_cast<int>(mesh.textures.size());
    out->radius = mesh.radius;
    return 0;
}

int ogccdb_rt_models_get_texture(ogccdb_rt_models* m, int i, int texture, ogccdb_rt_texture* out) {
    const ModelInstance* inst = instance_of(m, i);
    if (!inst || !out || texture < 0 || static_cast<std::size_t>(texture) >= inst->mesh->textures.size()) return -1;
    const std::shared_ptr<const MeshTexture>& t = inst->mesh->textures[static_cast<std::size_t>(texture)];
    if (!t) return -1;
    out->id = m->texture_ids.of(t);
    out->width = t->width;
    out->height = t->height;
    out->rgba = t->rgba.data();
    out->has_alpha = t->channels == 2 || t->channels == 4;
    return 0;
}

void ogccdb_rt_models_get_stats(const ogccdb_rt_models* m, ogccdb_rt_model_stats* out) {
    if (!m || !out) return;
    const ModelStats s = m->layer->stats();
    out->instances = s.instances;
    out->waiting = s.waiting_for_model;
    out->queued = s.queued;
    out->network_tiles = s.networks;
    out->failed_total = s.failed_total;
}

void ogccdb_rt_models_wait_idle(const ogccdb_rt_models* m) {
    if (m) m->layer->wait_idle();
}

void ogccdb_rt_geodetic_to_ecef(double lat_deg, double lon_deg, double height, double out[3]) {
    const Vec3d p = geodetic_to_ecef({lat_deg, lon_deg, height});
    out[0] = p.x;
    out[1] = p.y;
    out[2] = p.z;
}

void ogccdb_rt_ecef_to_geodetic(const double in[3], double* lat_deg, double* lon_deg, double* height) {
    const Geodetic g = ecef_to_geodetic(vec(in));
    if (lat_deg) *lat_deg = g.lat;
    if (lon_deg) *lon_deg = g.lon;
    if (height) *height = g.height;
}

}  // extern "C"
