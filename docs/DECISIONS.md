# Decisions

- 2026-11-10 — The runtime is engine-neutral C++17 with a plain C API, so engine adapters
  (in their own languages) and the viewer share one implementation of LOD selection,
  paging, caching and async loading. Meshes are ECEF float offsets from a double centre;
  adapters convert to their engine's frame.
- 2026-11-10 — Render tiles follow the CDB tile tree. A tile refines only into all its
  visible children at once, and a child with no tile of its own is drawn from its finest
  ancestor's data. CDB 1.3 says each tile's parent exists (Vol 1 §7.1.2.2 Requirement 15)
  but does not ask for all four siblings, so partial coverage at a LOD is expected.
- 2026-11-10 — Refinement metric: the screen size of one data-grid spacing of the tile's
  LOD (raster_size(lod) elements per geocell side, Vol 1 §7.1.2). The spec is silent on
  rendering, so this is our choice. Default threshold 1.5 px.
- 2026-11-10 — Elevation posts are corner-aligned (Vol 1 §10.6.1): the strip past the last
  post on the east and south edges belongs to the neighbour tile. Meshes take the nearest
  post there and hide the small step with skirts. (Superseded 2026-12-13, below.)
- 2026-11-10 — `children` of a tile is implemented here (inverse of
  `ogccdb::cdb13::parent_tile`, Vol 1 §7.1.2.3). It is pure addressing and should move to
  ogccdb-core in its next minor release.
- 2026-12-11 — Engines use the runtime as a shared library (`ogccdb_runtime_c`) that
  exports only the C API and hides everything else (version script, `--exclude-libs`).
  The engine plugin loads it with `dlopen(RTLD_LOCAL | RTLD_DEEPBIND)`, so the runtime's
  C++ standard library and GDAL never resolve to same-named symbols in the engine
  process, whose C++ standard library and bundled third-party code can differ.
  (Superseded 2026-12-15, below.)
- 2026-12-11 — Engine world frame: local east-north-up at an origin (default: centre of
  the store's extent), X east, Y south, Z up, centimetres, earth curvature kept. Tiles
  are components placed at their double-precision centre with float vertex offsets.
  A georeferencing component of the engine is not used, to keep the plugin small.
- 2026-12-11 — The engine plugin switches the visible tile set only when every tile
  of the new set is uploaded (uploads are capped per frame), so it never shows holes;
  this mirrors the runtime's own rule that a tile stays drawn until its children are
  ready (2026-11-10 entry above). (Refined 2026-12-13, below.)
- 2026-12-13 — The strip past the last post on an elevation tile's east and south edges
  (Vol 1 §10.6.1) is interpolated towards the neighbour tiles' posts on that edge, of
  whatever LOD covers it, read through the same cache; the flat nearest-post strip is
  kept only where there is no neighbour (store edge). A step of one post spacing of
  slope showed as a dark wall in the engine, whose lighting shades the vertical skirt.
- 2026-12-13 — The plugin switches per region instead of the whole set: drawn and shown
  tiles that overlap (one covers the other) form a region, which switches once its drawn
  tiles are uploaded. Waiting for the whole set left the screen edges empty while the
  camera moved, since the set changed every frame and never completed.
- 2026-12-15 — The engine plugin loads the shared library with
  `dlmopen(LM_ID_NEWLM, RTLD_NOW | RTLD_LOCAL)`: a link-map namespace of its own, with
  its own C and C++ standard libraries. The engine executable on Linux exports its own
  C++ runtime (operator new/delete, `__cxa_*`, the personality routine). With plain
  local binding the runtime's exceptions (rethrown from worker threads) went through
  that runtime and aborted ("foreign exception"); with `RTLD_DEEPBIND` the system C++
  library, already loaded and bound to the engine's allocator, and PROJ freed each
  other's memory at load time. Only C types and runtime-owned memory cross the C API.
- 2026-12-21 — Models from real stores. Choices where the spec is silent or a store departs from it:
  - Point Z of 10 km or more (stores write 99999 for "no value") counts as 0, so the model stands on the terrain.
  - Tiled 2D models (dataset 310): vertex X and Y are read as degrees. Vol 6 asks for a geodetic header for T2DModels; a store seen in use writes a flat-earth header with offsets from the tile's south-west corner instead. When every vertex lies within the tile's size, X and Y are taken as such offsets, else as longitude and latitude. Z is the height above the terrain (the store has 0 everywhere), and each vertex is laid on the terrain height there.
  - Tiled 2D tiles follow the vector rule: a finer tile replaces its coarser parent (Vol 1 §10.7.1.6.4); a parent is refined when the camera is within 3 tile sizes.
  - Models are loaded and kept only while inside the view and at least `min_pixels` wide; textures are no larger than the model's size on screen (power-of-two buckets, 16-2048 px) and are baked into colours under 64 px.
- 2026-12-21 — Light points in `ModelLayer::lights()`: the airport (S004) and environmental (S005) light components of GSFeature, out to `ModelView::light_distance` (20 km), with the look of their light type from ogccdb-core. LPH (light phase) is read as milliseconds into the flash cycle; the spec gives no unit here. Directional lights without AO1 shine all round.
- 2026-12-22 — Light range along the ground: `ModelView::light_distance` is measured from the point under the camera (great circle, mean earth radius), not in a straight line, so lights stay when the camera climbs. Lights fade over the last fifth of it. Which tile holds the lights was first kept a level-of-detail choice on the straight distance (a finer tile only near the camera), which left a city as two dots from 1000 km up (the coarse tiles of the real store hold few lights); `ModelView::lights_full_detail` (default on) now takes the finest tile in range instead, the range and the merge keeping the count down. Off, a tile is refined only near the camera, or while no coarser tile has lights. Lights that overlap on screen (`light_merge_pixels`) are merged into one with a `weight`, and the cell grows until at most `max_lights` remain. Spec: CDB 1.3 Vol 1 says nothing about draw ranges of light points; this is a rendering choice.
- 2026-12-25 — Networks (roads 201, railways 202, power lines 203, hydrography 204) are published by `ModelLayer` as draped instances, one mesh per tile, like tiled 2D models. CDB 1.3 gives these features attributes but no rendering rules, so these are our choices:
  - Lines are flat ribbons WGP metres wide (Vol 1 §10.7.1.3, Width). Without WGP: roads 7 m, railways 4 m, water 8 m. They are cut every post spacing of the tile's LOD (10 m at least) to follow the terrain. Heights follow Requirement 111.
  - Power lines are two wires WGP metres apart (6 m without it), HGT metres above the terrain (15 m without it), with a plain post at each vertex. Only the pre-OGC CDB 3.2 (Vol 2 Annex A §A.2.4) describes such a generic line. Figure points of the network (pylon models) are not read yet.
  - Hydrography polygons are filled; a Z in them counts as one height for the whole polygon.
  - One plain colour per dataset: the materials of the store (VCMT) are not used.
  - A finer tile replaces its coarser parent (Vol 1 §10.7.1.6.4), which stays drawn until the finer one is loaded.
  - Water lies under railways, railways under roads, roads under tiled 2D models.
  - Triangles of tiled 2D models are cut too (30 m at least), so that a long runway follows the terrain between its corners. All faces of a tile are cut along one grid and take their height from its points: markings and pavement then share one surface, and markings do not sink into it on uneven ground.
  - `ModelView::networks` is off by default in C++, so that programs made for 0.3.0 draw what they did; it is on in the C API, which is new. The version is 0.3.1 because nothing that existed changed.
  - The airport network (201 S003) is left out: it repeats the runways and taxiways of the tiled 2D models.
- 2026-12-25 — `ModelLayer` in the C API (`ogccdb_rt_models_*`). Meshes, textures and placed models carry numbers that stay the same between frames and are not used again, so an engine can keep what it uploaded without comparing contents. Light points are not in the C API yet.
