#include <gtest/gtest.h>

#include <filesystem>
#include <random>

#include "ogccdb/cdb13/lod.hpp"
#include "ogccdb/cdb13/store.hpp"
#include "ogccdb/runtime/geodesy.hpp"
#include "ogccdb/runtime/terrain.hpp"

namespace fs = std::filesystem;
using namespace ogccdb;
using namespace ogccdb::runtime;

namespace {
const Geocell kCell{47, 8};

// A small store: Elevation and Imagery from LOD -10 to -5 (at most 32 x 32).
fs::path make_store() {
    std::mt19937 rng(42);
    // One folder per test: ctest -j runs the tests side by side.
    const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
    const fs::path root = fs::temp_directory_path() / (std::string("ogccdb_runtime_test_") + test->name());
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);
    for (int lod = cdb13::kMinLod; lod <= -5; ++lod) {
        const int n = cdb13::raster_size(lod);
        cdb13::ElevationTile e{{kCell, lod, 0, 0}, std::vector<float>(static_cast<std::size_t>(n) * n, 500.0f)};
        store.write_elevation(e);
        cdb13::ImageryTile img{{kCell, lod, 0, 0}, cdb13::kYearlyVsti, 3,
                               std::vector<std::uint8_t>(static_cast<std::size_t>(n) * n * 3, 120)};
        store.write_imagery(img);
    }
    return root;
}

Camera above(double height) {
    Camera c;
    c.position = geodetic_to_ecef({47.5, 8.5, height});
    c.direction = -ellipsoid_up(47.5, 8.5);
    c.up = local_north(47.5, 8.5);
    c.aspect = 1.0;
    c.viewport_height = 800;
    c.near_plane = 1.0;
    c.far_plane = 2.0e7;
    return c;
}
}  // namespace

TEST(Terrain, StreamsDownToTheFinestLod) {
    const fs::path root = make_store();
    {
        TerrainOptions o;
        o.mesh.resolution = 8;
        o.worker_threads = 2;
        o.selection.extra_lods = 0;
        Terrain terrain(root, o);
        EXPECT_EQ(terrain.index().elevation_count(), 6u);
        EXPECT_EQ(terrain.index().imagery_count(), 6u);

        const Camera cam = above(2000);
        // Each round refines at most one LOD.
        int finest = cdb13::kMinLod - 1;
        for (int i = 0; i < 40; ++i) {
            const auto& draw = terrain.update(cam);
            terrain.wait_idle();
            for (const DrawTile& d : draw) finest = std::max(finest, d.tile.lod);
        }
        const auto& draw = terrain.update(cam);
        ASSERT_FALSE(draw.empty());
        // The store ends at LOD -5, so nothing finer is drawn.
        EXPECT_EQ(finest, -5);
        EXPECT_EQ(draw[0].tile.lod, -5);
        const TerrainTile& t = *draw[0].data;
        EXPECT_EQ(t.elevation_source, (TileAddress{kCell, -5, 0, 0}));
        EXPECT_EQ(t.image.width, 32);
        EXPECT_NEAR(t.mesh.min_height, 500.0f, 1e-3);
        const TerrainStats s = terrain.stats();
        EXPECT_EQ(s.failed_total, 0u);
        EXPECT_GE(s.loaded_total, 6u);
        EXPECT_EQ(s.drawn, 1u);
    }
    fs::remove_all(root);
}

TEST(Terrain, TightBudgetKeepsTheTilesInUse) {
    const fs::path root = make_store();
    {
        TerrainOptions o;
        o.mesh.resolution = 8;
        o.worker_threads = 2;
        o.selection.extra_lods = 0;
        o.tile_budget_bytes = 1;  // every tile not in use is dropped at once
        Terrain terrain(root, o);
        const Camera cam = above(2000);
        for (int i = 0; i < 40; ++i) {
            terrain.update(cam);
            terrain.wait_idle();
        }
        // Once converged, the view stays at the finest LOD frame after frame.
        for (int i = 0; i < 10; ++i) {
            const auto& draw = terrain.update(cam);
            ASSERT_EQ(draw.size(), 1u);
            EXPECT_EQ(draw[0].tile.lod, -5);
        }
        EXPECT_EQ(terrain.stats().queued, 0u);
    }
    fs::remove_all(root);
}

TEST(Terrain, RejectsAFolderThatIsNotACdb) {
    EXPECT_THROW(Terrain(fs::temp_directory_path() / "ogccdb_runtime_missing"), std::runtime_error);
}

TEST(Terrain, NeighbourGeocellsMeetWithoutAStep) {
    // Two geocells side by side, Elevation only, heights of one tilted plane.
    const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
    const fs::path root = fs::temp_directory_path() / (std::string("ogccdb_runtime_test_") + test->name());
    fs::remove_all(root);
    {
        cdb13::Store store = cdb13::Store::create(root);
        for (const Geocell g : {Geocell{47, 8}, Geocell{47, 9}}) {
            for (int lod = cdb13::kMinLod; lod <= -5; ++lod) {
                const int n = cdb13::raster_size(lod);
                const GeoExtent e = cdb13::extent(TileAddress{g, lod, 0, 0});
                cdb13::ElevationTile t{{g, lod, 0, 0}, std::vector<float>(static_cast<std::size_t>(n) * n)};
                for (int j = 0; j < n; ++j) {
                    for (int i = 0; i < n; ++i) {
                        const double lon = e.west + (e.east - e.west) * i / n;
                        t.elevation[static_cast<std::size_t>(j) * n + i] = static_cast<float>(1000.0 * (lon - 8.0));
                    }
                }
                store.write_elevation(t);
            }
        }
    }
    {
        TerrainOptions o;
        o.mesh.resolution = 8;
        o.worker_threads = 2;
        o.selection.extra_lods = 0;
        Terrain terrain(root, o);
        Camera cam = above(2000);
        cam.position = geodetic_to_ecef({47.5, 9.0, 300000.0});
        cam.direction = -ellipsoid_up(47.5, 9.0);
        cam.up = local_north(47.5, 9.0);
        for (int i = 0; i < 40; ++i) {
            terrain.update(cam);
            terrain.wait_idle();
        }
        const auto& draw = terrain.update(cam);
        const int side = o.mesh.resolution + 1;
        int pairs = 0;
        for (const DrawTile& a : draw) {
            for (const DrawTile& b : draw) {
                const GeoExtent ea = cdb13::extent(a.tile), eb = cdb13::extent(b.tile);
                if (a.tile.lod != b.tile.lod || ea.east != eb.west || ea.south != eb.south) continue;
                ++pairs;
                for (int j = 0; j < side; ++j) {
                    const std::size_t ka = static_cast<std::size_t>(j) * side + o.mesh.resolution;
                    const std::size_t kb = static_cast<std::size_t>(j) * side;
                    EXPECT_NEAR(a.data->mesh.heights[ka], b.data->mesh.heights[kb], 1e-2) << "row " << j;
                }
            }
        }
        EXPECT_GE(pairs, 1);
        EXPECT_EQ(terrain.stats().failed_total, 0u);
    }
    fs::remove_all(root);
}

TEST(Terrain, GroundHeightComesFromTheFinestElevation) {
    const fs::path root = make_store();
    TerrainOptions o;
    o.worker_threads = 1;
    Terrain terrain(root, o);
    // Every post of the test store is 500 m.
    const auto h = terrain.ground_height(47.5, 8.5);
    ASSERT_TRUE(h);
    EXPECT_NEAR(*h, 500.0, 1e-3);
    EXPECT_FALSE(terrain.ground_height(10.5, 10.5));  // no elevation there
}
