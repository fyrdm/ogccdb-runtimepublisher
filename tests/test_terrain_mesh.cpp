#include <gtest/gtest.h>

#include <cmath>

#include "ogccdb/cdb13/lod.hpp"
#include "ogccdb/runtime/geodesy.hpp"
#include "ogccdb/runtime/terrain_mesh.hpp"
#include "ogccdb/runtime/tile_tree.hpp"

using namespace ogccdb;
using namespace ogccdb::runtime;

namespace {
const Geocell kCell{47, 8};

cdb13::ElevationTile ramp_elevation(TileAddress t) {
    const int n = cdb13::raster_size(t.lod);
    cdb13::ElevationTile e{t, {}};
    e.elevation.resize(static_cast<std::size_t>(n) * n);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) e.elevation[static_cast<std::size_t>(j) * n + i] = static_cast<float>(100 * i);
    }
    return e;
}
}  // namespace

TEST(TerrainMesh, SampleHeightFollowsCornerPosts) {
    const auto e = ramp_elevation({kCell, -6, 0, 0});  // 16 x 16 posts over 1 degree
    EXPECT_NEAR(sample_height(e, 47.5, 8.0), 0.0, 1e-6);
    EXPECT_NEAR(sample_height(e, 47.5, 8.0 + 3.0 / 16), 300.0, 1e-3);
    EXPECT_NEAR(sample_height(e, 47.5, 8.0 + 3.5 / 16), 350.0, 1e-3);
    EXPECT_NEAR(sample_height(e, 47.5, 9.0), 1500.0, 1e-3);  // past the last post: clamped
}

namespace {
// Heights of a plane, h = 1000 m per degree east + 300 m per degree north, at the posts of `t`.
cdb13::ElevationTile plane_elevation(TileAddress t) {
    const int n = cdb13::raster_size(t.lod);
    const GeoExtent e = cdb13::extent(t);
    cdb13::ElevationTile out{t, {}};
    out.elevation.resize(static_cast<std::size_t>(n) * n);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const double lon = e.west + (e.east - e.west) * i / n, lat = e.north - (e.north - e.south) * j / n;
            out.elevation[static_cast<std::size_t>(j) * n + i] = static_cast<float>(1000.0 * (lon - 8.0) + 300.0 * (lat - 46.0));
        }
    }
    return out;
}
double plane(double lat, double lon) { return 1000.0 * (lon - 8.0) + 300.0 * (lat - 46.0); }
}  // namespace

TEST(TerrainMesh, SampleHeightTakesTheEdgesFromTheNeighbours) {
    // Four geocells of 16 x 16 posts; (47, 8) has neighbours east, south and south-east.
    const auto here = plane_elevation({{47, 8}, -6, 0, 0});
    const auto east = plane_elevation({{47, 9}, -6, 0, 0});
    const auto south = plane_elevation({{46, 8}, -6, 0, 0});
    const auto south_east = plane_elevation({{46, 9}, -6, 0, 0});
    const ElevationEdges edges{&east, &south, &south_east};
    const double d = 1.0 / 16;
    // Inside the posts nothing changes.
    EXPECT_NEAR(sample_height(here, 47.5, 8.0 + 3.5 * d, edges), plane(47.5, 8.0 + 3.5 * d), 1e-3);
    // The strip past the last post now reaches the neighbours' posts.
    EXPECT_NEAR(sample_height(here, 47.5, 9.0, edges), plane(47.5, 9.0), 1e-3);
    EXPECT_NEAR(sample_height(here, 47.5, 9.0 - 0.5 * d, edges), plane(47.5, 9.0 - 0.5 * d), 1e-3);
    EXPECT_NEAR(sample_height(here, 47.0, 8.5, edges), plane(47.0, 8.5), 1e-3);
    EXPECT_NEAR(sample_height(here, 47.0, 9.0, edges), plane(47.0, 9.0), 1e-3);
    EXPECT_NEAR(sample_height(here, 47.0 + 0.25 * d, 9.0 - 0.25 * d, edges),
                plane(47.0 + 0.25 * d, 9.0 - 0.25 * d), 1e-3);
    // Without neighbours the strip is flat at the last post, as before.
    EXPECT_NEAR(sample_height(here, 47.5, 9.0), plane(47.5, 9.0 - d), 1e-3);
    // A coarser neighbour works too: its surface at the shared edge.
    const auto coarse_east = plane_elevation({{47, 9}, -8, 0, 0});
    EXPECT_NEAR(sample_height(here, 47.5, 9.0, {&coarse_east, nullptr, nullptr}),
                sample_height(coarse_east, 47.5, 9.0), 1e-3);
}

TEST(TerrainMesh, NeighbourMeshesMeetWithoutAStep) {
    const auto west = plane_elevation({{47, 8}, -6, 0, 0});
    const auto east = plane_elevation({{47, 9}, -6, 0, 0});
    MeshOptions o;
    o.resolution = 8;
    const int side = o.resolution + 1;
    // The east quarter-tiles (LOD 1) of the west cell and the west ones of the east cell.
    for (int u = 0; u < 2; ++u) {
        const TerrainMesh a = build_terrain_mesh({{47, 8}, 1, u, 1}, &west, o, {&east, nullptr, nullptr});
        const TerrainMesh b = build_terrain_mesh({{47, 9}, 1, u, 0}, &east, o);
        const TerrainMesh flat = build_terrain_mesh({{47, 8}, 1, u, 1}, &west, o);
        double worst_before = 0.0;
        for (int j = 0; j < side; ++j) {
            const std::size_t ka = static_cast<std::size_t>(j) * side + o.resolution, kb = static_cast<std::size_t>(j) * side;
            EXPECT_NEAR(a.heights[ka], b.heights[kb], 1e-3) << "row " << j;
            worst_before = std::max(worst_before, std::abs(static_cast<double>(flat.heights[ka] - b.heights[kb])));
        }
        EXPECT_NEAR(worst_before, 1000.0 / 16, 1e-2);  // one post spacing of the slope: the old step
    }
}

TEST(TerrainMesh, GridAndSkirt) {
    const TileAddress t{kCell, -6, 0, 0};
    const auto e = ramp_elevation(t);
    MeshOptions o;
    o.resolution = 8;
    const TerrainMesh m = build_terrain_mesh(t, &e, o);
    EXPECT_EQ(m.vertex_count(), 9u * 9u + 4u * 8u);
    EXPECT_EQ(m.indices.size(), 8u * 8u * 6u + 4u * 8u * 6u);
    EXPECT_EQ(m.positions.size(), m.vertex_count() * 3);
    EXPECT_EQ(m.uvs.size(), m.vertex_count() * 2);
    EXPECT_FLOAT_EQ(m.min_height, 0.0f);
    EXPECT_NEAR(m.max_height, 1500.0f, 1e-2);
    for (std::uint32_t i : m.indices) EXPECT_LT(i, m.vertex_count());

    // Vertex 0 is the north-west corner at height 0.
    const Vec3d nw = m.center + Vec3d{m.positions[0], m.positions[1], m.positions[2]};
    const Geodetic g = ecef_to_geodetic(nw);
    EXPECT_NEAR(g.lat, 48.0, 1e-6);
    EXPECT_NEAR(g.lon, 8.0, 1e-6);
    EXPECT_NEAR(g.height, 0.0, 0.05);
    // Normals point up-ish and lean west where the ground rises to the east.
    const Vec3d n{m.normals[3 * 40], m.normals[3 * 40 + 1], m.normals[3 * 40 + 2]};
    EXPECT_GT(dot(n, m.up), 0.9);
    EXPECT_LT(dot(n, local_east(47.5, 8.5)), 0.0);
}

TEST(TerrainMesh, ChildTileUsesAncestorElevation) {
    const auto e = ramp_elevation({kCell, -6, 0, 0});
    MeshOptions o;
    o.resolution = 4;
    const TerrainMesh m = build_terrain_mesh({kCell, 1, 0, 1}, &e, o);  // south-east quarter
    EXPECT_NEAR(m.min_height, 800.0f, 1e-2);
    EXPECT_NEAR(m.max_height, 1500.0f, 1e-2);
    EXPECT_THROW(build_terrain_mesh({{47, 9}, 1, 0, 0}, &e, o), std::invalid_argument);
    const TerrainMesh flat = build_terrain_mesh({kCell, 1, 0, 1}, nullptr, o);
    EXPECT_FLOAT_EQ(flat.max_height, 0.0f);
}

TEST(TerrainMesh, CropImagery) {
    const TileAddress src{kCell, -7, 0, 0};  // 8 x 8 pixels
    cdb13::ImageryTile img{src, cdb13::kYearlyVsti, 1, {}};
    for (int j = 0; j < 8; ++j) {
        for (int i = 0; i < 8; ++i) img.pixels.push_back(static_cast<std::uint8_t>(10 * j + i));
    }
    const Image whole = crop_imagery(src, img);
    EXPECT_EQ(whole.width, 8);
    EXPECT_EQ(whole.rgb.size(), 8u * 8u * 3u);
    // LOD 1, U 0 (south), R 1 (east): rows 4..7, columns 4..7.
    const Image q = crop_imagery({kCell, 1, 0, 1}, img);
    ASSERT_EQ(q.width, 4);
    ASSERT_EQ(q.height, 4);
    EXPECT_EQ(q.rgb[0], 44);
    EXPECT_EQ(q.rgb[1], 44);
    EXPECT_EQ(q.rgb.back(), 77);
    // Finer than the source has pixels: at least one pixel.
    const Image tiny = crop_imagery({kCell, 5, 0, 0}, img);
    EXPECT_EQ(tiny.width, 1);
    EXPECT_EQ(tiny.rgb[0], 70);
}
