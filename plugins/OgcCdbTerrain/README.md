# OgcCdbTerrain engine plugin

A thin plugin for a C++ game engine whose plugins are described by a `.uplugin`
file (engine 5.x). It shows the terrain of an OGC CDB 1.3 store, Elevation and
Imagery, around the camera, in the editor viewport and in play. Everything else
(choosing tiles by LOD, paging, caching, loading on worker threads, meshing)
happens in the runtime, which the plugin loads as the shared library
`libogccdb_runtime_c.so` through its C API.

Status: first version. Linux and Windows (x64).

## Install into a project

1. Create (or open) a C++ project with the engine. A Blueprint-only project gets a
   C++ module when you add any C++ class from the editor.
2. From this repository, on Linux:
   ```bash
   scripts/stage-engine-plugin.sh <project folder>
   ```
   On Windows, from a PowerShell with the conda environment and the compiler's x64
   developer environment active (as for the viewer's `scripts\build-all.ps1`):
   ```powershell
   scripts\stage-engine-plugin.ps1 <project folder>
   ```
   On Windows the DLLs the runtime loads (GDAL and its dependencies) and GDAL's
   format plugins are copied next to `ogccdb_runtime_c.dll`.
   It builds ogccdb-core and the runtime (`libogccdb_runtime_c.so`, which exports
   only the `ogccdb_rt_*` functions) and copies the plugin with the library to
   `<project>/Plugins/OgcCdbTerrain`. Needs the same packages as building the
   runtime (GDAL, pugixml, CMake, Ninja).
3. Build the project's editor target with the engine's build script, or open the
   project and accept the prompt to build missing modules.
4. In the level: Place Actors, search **CDB Terrain**, drop it in, and set
   **CDB Path** to the store's root folder (the one with `Metadata` and `Tiles`).
   Press **Move Editor Camera To Origin** in its details panel.

## The actor

| Setting | Default | What it does |
|---|---|---|
| CDB Path | | Root folder of the store. |
| Origin At Store Centre | on | Origin at the centre of the store's extent. Off: use Origin Latitude/Longitude. |
| Origin Height | 0 m | Height that sits at Z = 0. Set it near the terrain height to keep the level near Z = 0. |
| Max Screen Error | 1.5 px | Refine while one data texel covers more pixels than this. |
| Mesh Resolution | 32 | Grid cells per tile side. |
| Extra Lods | 3 | LODs refined past the finest data, for smoother close-ups. |
| Max Uploads Per Frame | 8 | New tiles handed to the engine per frame (0: all). |
| Max Hidden Tiles | 128 | Hidden tiles kept for reuse. |
| Tile Budget MB | 768 | Memory of built tiles inside the runtime. |
| Collision | off | Collision for tiles (walking, traces). |
| Tile Material | | Needs a texture parameter named **Texture Parameter Name** (default `Imagery`). Empty: the editor makes a plain one; a packaged game needs one set. |
| Reverse Winding | off | Turn on if the terrain shows only from below. |
| Update In Editor | on | Stream for the editor viewport camera when not playing. |

`Status` in the details panel (and on screen while playing) shows tiles drawn,
loading and failed, or why the store did not open.

Automation test `OgcCdb.Terrain.StreamsAStore` streams a store with no viewport; set
`OGCCDB_TEST_CDB` to a store folder and run
`<editor command-line program> <project>.uproject -ExecCmds="Automation RunTests OgcCdb; Quit" -unattended -nullrhi`.

**CDB Fly Pawn** and **CDB Fly Game Mode**: a free-flying camera for play, from 5 m/s
to 5 km/s (mouse wheel; Shift for 5 times faster). Set the level's GameMode Override
(World Settings) to CDB Fly Game Mode to fly with it.

Blueprint functions: **Geodetic To World** and **World To Geodetic** convert
between WGS-84 latitude, longitude, height and world positions.

## World frame

A local east-north-up frame at the origin, attached to the actor: X east, Y south,
Z up (the engine's left-handed, Z-up axes), centimetres. The earth's curvature is
kept: 10 km from the origin the ground is about 8 m below the tangent plane. Tile
centres are placed in double precision and vertices are float offsets from them.

Heights are those of the store (CDB 1.3 stores heights above the WGS-84 ellipsoid,
Vol 1 §10.6.1; a store built with geoid heights keeps those).

## How tiles reach the screen

Each frame the actor gives the runtime the camera (converted to ECEF) and gets the
tiles that cover the view. New tiles become mesh components with a texture. The
screen switches region by region: where new tiles replace shown ones (a tile and its
children), the switch waits until all the new tiles there are uploaded; a tile over
ground nothing shows yet (it just came into view) appears as soon as it is uploaded.
So there are no holes or overlaps while uploads are spread over frames, and turning
the camera does not wait for the whole view. Hidden tiles are kept for
reuse and the ones seen longest ago are destroyed. The plain C++ parts of this
(`OgcCdbGeoFrame.h`, `OgcCdbTileResidency.h`) are unit-tested with the runtime.

## Loading the library

Linux: the module loads `Source/ThirdParty/OgcCdbRuntime/lib/libogccdb_runtime_c.so`
from the plugin folder (override with the environment variable
`OGCCDB_RUNTIME_LIBRARY`) into a link-map namespace of its own (`dlmopen`), so the
runtime, the C and C++ standard libraries and GDAL keep their own symbols apart from
the engine's, which exports its own C++ runtime. GDAL and pugixml come from the system, as for the other ogccdb programs.

Windows: it loads `Source/ThirdParty/OgcCdbRuntime/bin/ogccdb_runtime_c.dll` with that
folder on the DLL search path, and points GDAL at the `gdalplugins` folder there.
PROJ's database and GDAL's data files are bundled in `Source/ThirdParty/OgcCdbRuntime/share`;
the plugin sets the GDAL options `PROJ_DATA` and `GDAL_DATA` to them, so `PROJ_LIB` or
`GDAL_DATA` set machine-wide by other installations are not used.

## Limits of this version

- Textures have no mipmaps, so far imagery can shimmer.
- One imagery component (the runtime default); no Vstlm, vectors or models.
- A packaged game needs a Tile Material set and the system libraries on the target.
