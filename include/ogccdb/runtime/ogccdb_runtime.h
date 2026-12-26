/* Plain C interface to the ogccdb runtime, for engines and languages that
 * cannot use the C++ API. Positions are ECEF metres (WGS-84); tile vertex
 * positions are relative to the tile's double-precision centre.
 *
 * Typical frame loop:
 *   n = ogccdb_rt_update(terrain, &camera);
 *   for i in 0..n-1: ogccdb_rt_get_tile(terrain, i, &tile);
 *       upload the tile once per (geocell, lod, u, r), then draw it.
 * Pointers in ogccdb_rt_tile stay valid until the next ogccdb_rt_update(). */
#ifndef OGCCDB_RUNTIME_H
#define OGCCDB_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

/* OGCCDB_RT_API marks the functions of the C API. The shared library
 * (ogccdb_runtime_c) exports only these; programs that link it directly on
 * Windows define OGCCDB_RT_USING_SHARED. Static linking needs nothing. */
#if defined(OGCCDB_RT_BUILDING_SHARED)
#  if defined(_WIN32)
#    define OGCCDB_RT_API __declspec(dllexport)
#  else
#    define OGCCDB_RT_API __attribute__((visibility("default")))
#  endif
#elif defined(OGCCDB_RT_USING_SHARED) && defined(_WIN32)
#  define OGCCDB_RT_API __declspec(dllimport)
#else
#  define OGCCDB_RT_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ogccdb_rt_terrain ogccdb_rt_terrain;

typedef struct ogccdb_rt_options {
    int mesh_resolution;        /* grid cells per tile side */
    double max_screen_error;    /* pixels per data texel before refining */
    int max_lod;                /* finest LOD to refine to */
    int extra_lods;             /* LODs to refine past the finest data (finer meshes) */
    int worker_threads;         /* 0: from the CPU count */
    uint64_t tile_budget_bytes;
    uint64_t source_budget_bytes;
    int imagery_selector1;      /* imagery component (CS1, CS2) */
    int imagery_selector2;
} ogccdb_rt_options;

typedef struct ogccdb_rt_camera {
    double position[3];
    double direction[3];
    double up[3];
    double fov_y;        /* radians */
    double aspect;       /* width / height */
    int viewport_height; /* pixels */
    double near_plane;
    double far_plane;
} ogccdb_rt_camera;

typedef struct ogccdb_rt_tile {
    int geocell_lat, geocell_lon, lod, u, r;
    double center[3];
    float up[3];
    float min_height, max_height;
    int vertex_count;
    const float* positions; /* 3 per vertex */
    const float* normals;   /* 3 per vertex */
    const float* uvs;       /* 2 per vertex, (0, 0) at the north-west corner */
    const float* heights;   /* 1 per vertex */
    int index_count;
    const uint32_t* indices;
    int image_width, image_height; /* 0 if the tile has no imagery */
    const uint8_t* image_rgb;      /* rows from the north, 3 bytes per pixel */
} ogccdb_rt_tile;

typedef struct ogccdb_rt_stats {
    uint64_t frame;
    uint64_t drawn, queued, loading, resident;
    uint64_t tile_bytes, source_bytes;
    uint64_t loaded_total, failed_total;
} ogccdb_rt_stats;

/* Fills `o` with the defaults. */
OGCCDB_RT_API void ogccdb_rt_default_options(ogccdb_rt_options* o);

/* Opens a CDB 1.3 store. `options` may be NULL. Returns NULL on error; see
 * ogccdb_rt_last_error(). */
OGCCDB_RT_API ogccdb_rt_terrain* ogccdb_rt_open(const char* cdb_root, const ogccdb_rt_options* options);
OGCCDB_RT_API void ogccdb_rt_close(ogccdb_rt_terrain* t);

/* Message of the last error on this thread; empty if none. */
OGCCDB_RT_API const char* ogccdb_rt_last_error(void);

/* Selects and queues tiles for `camera`; returns the number of tiles to draw,
 * or -1 on error. */
OGCCDB_RT_API int ogccdb_rt_update(ogccdb_rt_terrain* t, const ogccdb_rt_camera* camera);
/* Tile `i` of the last update; returns 0, or -1 if `i` is out of range. */
OGCCDB_RT_API int ogccdb_rt_get_tile(const ogccdb_rt_terrain* t, int i, ogccdb_rt_tile* out);
OGCCDB_RT_API void ogccdb_rt_get_stats(const ogccdb_rt_terrain* t, ogccdb_rt_stats* out);
/* Blocks until no tile is queued or loading. */
OGCCDB_RT_API void ogccdb_rt_wait_idle(const ogccdb_rt_terrain* t);

/* Sets a configuration option of the raster library the runtime reads with
 * (GDAL) for this process, for example GDAL_DRIVER_PATH when its format plugins
 * sit next to a bundled copy. Call before ogccdb_rt_open(). NULL `value` clears. */
OGCCDB_RT_API void ogccdb_rt_set_option(const char* key, const char* value);

/* Extent of the store's geocells in degrees; returns 0, or -1 if empty. */
OGCCDB_RT_API int ogccdb_rt_extent(const ogccdb_rt_terrain* t, double* south, double* west, double* north, double* east);

/* ---- 3D models and networks ------------------------------------------------
 * The models that point features place, the tiled 2D models (runways, aprons)
 * and the road, rail, power line and water networks, as meshes at positions.
 *   n = ogccdb_rt_models_update(models, &camera, &view);
 *   for i in 0..n-1: ogccdb_rt_models_get_instance(models, i, &instance);
 *       get and upload the mesh of a new instance.mesh_id once, and each new
 *       texture id once; many instances share a mesh, many meshes a texture.
 * Pointers stay valid until the next ogccdb_rt_models_update(). */
typedef struct ogccdb_rt_models ogccdb_rt_models;

typedef struct ogccdb_rt_model_options {
    int worker_threads;
    uint64_t mesh_budget_bytes; /* meshes and their textures */
    int max_texture_size;       /* largest texture side */
} ogccdb_rt_model_options;

typedef struct ogccdb_rt_model_view {
    int geospecific;      /* models of GSFeature points: 0 off */
    int geotypical;       /* models of GTFeature points: 0 off */
    int tiled_2d;         /* tiled 2D models: 0 off */
    int networks;         /* roads, railways, power lines, water: 0 off */
    double near_distance; /* metres from the camera, for models */
    double far_distance;
    double network_distance;
    int max_instances; /* the nearest ones are kept */
    double min_pixels; /* models smaller on screen are left out */
} ogccdb_rt_model_view;

typedef struct ogccdb_rt_instance {
    uint64_t id;      /* the placed model: the same in every frame, whatever its mesh */
    uint64_t mesh_id; /* never 0 and never used again for another mesh */
    double position[3];
    float axes[9]; /* images of the mesh's X, Y and Z axes in ECEF, scale included */
    float distance; /* metres from the camera */
    int draped;     /* 0: a solid model. Else it lies on the terrain: keep it in
                     * front of the terrain it covers, and a higher number on top
                     * of a lower one */
    int surface;    /* 1: a tile of tiled 2D models or of a network, listed while in
                     * range whether in view or not; when a finer or coarser tile
                     * takes its place it leaves the list. 0: a model, listed only
                     * while in view */
} ogccdb_rt_instance;

typedef struct ogccdb_rt_batch {
    uint32_t first_index;
    uint32_t index_count;
    int texture; /* index for ogccdb_rt_models_get_texture(), -1: none */
} ogccdb_rt_batch;

/* A mesh, right-handed, Z up, metres. Triangles are counter-clockwise seen from
 * the front, but models in use are not reliable in this: draw both sides. In a
 * draped mesh later batches lie on earlier ones. */
typedef struct ogccdb_rt_mesh {
    uint64_t id;
    int vertex_count;
    const float* positions; /* 3 per vertex */
    const float* normals;   /* 3 per vertex */
    const uint8_t* colors;  /* 4 per vertex, sRGB and alpha; multiplies the texture */
    const float* uvs;       /* 2 per vertex; v = 0 is the first row of the texture */
    int index_count;
    const uint32_t* indices;
    int batch_count;
    const ogccdb_rt_batch* batches; /* together all the indices */
    int texture_count;
    float radius; /* furthest vertex from the origin */
} ogccdb_rt_mesh;

typedef struct ogccdb_rt_texture {
    uint64_t id; /* the same for all meshes that share it; never 0, never used again */
    int width, height;
    const uint8_t* rgba; /* 4 bytes per pixel; the first row is v = 0 */
    int has_alpha;       /* 0: alpha is 255 everywhere */
} ogccdb_rt_texture;

typedef struct ogccdb_rt_model_stats {
    uint64_t instances;     /* drawn, with the tiles of networks and tiled 2D models */
    uint64_t waiting;       /* in view, not loaded yet */
    uint64_t queued;        /* tiles and models waiting or loading */
    uint64_t network_tiles; /* drawn */
    uint64_t failed_total;
} ogccdb_rt_model_stats;

OGCCDB_RT_API void ogccdb_rt_default_model_options(ogccdb_rt_model_options* o);
OGCCDB_RT_API void ogccdb_rt_default_model_view(ogccdb_rt_model_view* v);

/* The models and networks of the store of `terrain`, standing on its heights.
 * `options` may be NULL. Returns NULL on error. Close it with
 * ogccdb_rt_models_close(), before or after the terrain. */
OGCCDB_RT_API ogccdb_rt_models* ogccdb_rt_models_open(const ogccdb_rt_terrain* terrain,
                                                      const ogccdb_rt_model_options* options);
OGCCDB_RT_API void ogccdb_rt_models_close(ogccdb_rt_models* m);
/* 1 if the store has anything to place, else 0. */
OGCCDB_RT_API int ogccdb_rt_models_any(const ogccdb_rt_models* m);
/* Picks what to draw for `camera` and queues what is missing; returns the
 * number of instances, or -1 on error. `view` may be NULL (the defaults).
 * Draped instances come first, then the others, nearest first. */
OGCCDB_RT_API int ogccdb_rt_models_update(ogccdb_rt_models* m, const ogccdb_rt_camera* camera,
                                          const ogccdb_rt_model_view* view);
/* Instance `i` of the last update, its mesh, and texture `texture` of that
 * mesh; each returns 0, or -1 if out of range. */
OGCCDB_RT_API int ogccdb_rt_models_get_instance(const ogccdb_rt_models* m, int i, ogccdb_rt_instance* out);
OGCCDB_RT_API int ogccdb_rt_models_get_mesh(ogccdb_rt_models* m, int i, ogccdb_rt_mesh* out);
OGCCDB_RT_API int ogccdb_rt_models_get_texture(ogccdb_rt_models* m, int i, int texture, ogccdb_rt_texture* out);
OGCCDB_RT_API void ogccdb_rt_models_get_stats(const ogccdb_rt_models* m, ogccdb_rt_model_stats* out);
/* Blocks until nothing is queued or loading. */
OGCCDB_RT_API void ogccdb_rt_models_wait_idle(const ogccdb_rt_models* m);

OGCCDB_RT_API void ogccdb_rt_geodetic_to_ecef(double lat_deg, double lon_deg, double height, double out[3]);
OGCCDB_RT_API void ogccdb_rt_ecef_to_geodetic(const double in[3], double* lat_deg, double* lon_deg, double* height);

#ifdef __cplusplus
}
#endif

#endif /* OGCCDB_RUNTIME_H */
