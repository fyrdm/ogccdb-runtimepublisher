# ogccdb-runtimepublisher

Engine-neutral streaming of OGC CDB 1.3 terrain for real-time applications. It reads a
CDB store through [ogccdb-core](https://github.com/fyrdm/ogccdb-core) and publishes, per
frame, the tiles a camera needs as ready-to-upload meshes and textures. Renderers and
game engines only upload and draw; LOD choice, paging, caching and loading stay here.

C++17 library (`ogccdb::runtime`) with a plain C API (`ogccdb/runtime/ogccdb_runtime.h`)
for engine plugins and other languages. MIT licence.

## What it does

- **Tile tree** (`tile_tree.hpp`): per geocell, one tile per negative LOD, then a quadtree
  from LOD 0 (CDB 1.3 Vol 1 §7.1.2.3). Indexes the Elevation and Imagery tiles a store
  holds; tiles missing at a LOD are filled from the finest ancestor that has data.
- **Selection** (`selection.hpp`): view-frustum and horizon culling, screen-space error
  refinement (one data texel vs. pixels), and no holes: a tile stays drawn until all its
  visible children are ready. Can refine a few LODs past the finest data for finer meshes.
- **Meshes and textures** (`terrain_mesh.hpp`): a regular grid per tile with skirts,
  normals, UVs and per-vertex heights; positions are float offsets from a double ECEF
  centre, so they stay precise at any zoom. Imagery is cropped to the tile.
- **Streaming** (`terrain.hpp`): worker threads read and build tiles by priority; decoded
  source tiles are shared and cached; memory budgets drop tiles not drawn lately.
- **Models** (`models.hpp`, `model_mesh.hpp`): `ModelLayer` finds the point features that
  name a 3D model (MODL) in the GSFeature and GTFeature datasets, loads the model (a
  geospecific one from the GSModel archive of its MLOD tile, a geotypical one from the
  GTModel library), turns the OpenFlight file into a triangle mesh and publishes, per
  frame, the instances between a near and a far distance of the camera, nearest first.
  Position and heading follow CDB 1.3 Vol 1 §10.7.1.1.1 Requirement 108 (the terrain
  height comes from `Terrain::ground_height()`). Meshes carry texture coordinates and
  their textures (`.rgb` files, from the GTModel library or the GSModelTexture archives),
  decoded once and shared between models.
- **Networks** (`vector_mesh.hpp`, through `ModelLayer`): roads, railways, power lines
  and water (datasets 201 to 204) as meshes laid on the terrain, a tile at a time.
- **Geodesy** (`geodesy.hpp`): WGS-84 geodetic <-> ECEF.

## Build

Needs an installed ogccdb-core 0.7 (`cmake --install` of ogccdb-core to a prefix).

```bash
cmake -B build -S . -G Ninja -DCMAKE_PREFIX_PATH=$HOME/ogccdb-prefix
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix $HOME/ogccdb-prefix
```

Then `find_package(ogccdb-runtimepublisher 0.3 CONFIG REQUIRED)` and link `ogccdb::runtime`.

## C++ use

```cpp
#include "ogccdb/runtime/terrain.hpp"
using namespace ogccdb::runtime;

Terrain terrain("/data/CDB");
// each frame:
Camera cam;  // ECEF position, direction, up, fov, viewport height, near/far
const std::vector<DrawTile>& tiles = terrain.update(cam);
for (const DrawTile& t : tiles) {
    // upload t.data->mesh and t.data->image once per t.tile, then draw at
    // t.data->mesh.center (relative to the camera, in double precision)
}
```

## C use

```c
#include "ogccdb/runtime/ogccdb_runtime.h"

ogccdb_rt_terrain* t = ogccdb_rt_open("/data/CDB", NULL);
if (!t) fprintf(stderr, "%s\n", ogccdb_rt_last_error());
int n = ogccdb_rt_update(t, &camera);
for (int i = 0; i < n; ++i) {
    ogccdb_rt_tile tile;
    ogccdb_rt_get_tile(t, i, &tile);  /* key: geocell_lat/lon, lod, u, r */
}
ogccdb_rt_models* m = ogccdb_rt_models_open(t, NULL);  /* 3D models and networks */
n = ogccdb_rt_models_update(m, &camera, NULL);
for (int i = 0; i < n; ++i) {
    ogccdb_rt_instance instance;
    ogccdb_rt_models_get_instance(m, i, &instance);  /* mesh_id, position, axes */
}
ogccdb_rt_models_close(m);
ogccdb_rt_close(t);
```

Engines with other axis conventions convert ECEF to their own frame (for instance a local
east-north-up frame at a chosen origin) in their adapter.

## Shared library for engines

`-DOGCCDB_RUNTIME_BUILD_SHARED_C=ON` also builds `libogccdb_runtime_c.so`: the runtime,
ogccdb-core and everything they use in one shared library that exports only the
`ogccdb_rt_*` functions. A program loads it at run time and looks the functions up by
name, so it does not need the same compiler or C++ standard library as the runtime.
ogccdb-core must then be built with `-DCMAKE_POSITION_INDEPENDENT_CODE=ON`.

## Engine plugin

The game-engine plugin that streams a store through the shared library lives in a
repository of its own since 2026-12-16, with its full history.

## Status

0.3.1: Elevation, Imagery (one component), 3D models, light points and networks. Consumers:
[ogccdb-viewer](https://github.com/fyrdm/ogccdb-viewer) and the engine plugin. Next:
Imagery components and Vstlm, texture mipmaps.
