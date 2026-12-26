// Loads ogccdb_runtime_c the way an engine plugin does: dlmopen into a new
// link-map namespace, functions looked up by name. Checks that only the C API is
// exported and that a store streams through it.
#include <dlfcn.h>
#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include "ogccdb/cdb13/lod.hpp"
#include "ogccdb/cdb13/model_gen.hpp"
#include "ogccdb/cdb13/model_store.hpp"
#include "ogccdb/cdb13/store.hpp"
#include "ogccdb/cdb13/vector_attributes.hpp"
#include "ogccdb/runtime/ogccdb_runtime.h"

namespace fs = std::filesystem;
using namespace ogccdb;

namespace {

struct Library {
    void* handle = dlmopen(LM_ID_NEWLM, OGCCDB_RT_SHARED_LIBRARY, RTLD_NOW | RTLD_LOCAL);
    ~Library() {
        if (handle) dlclose(handle);
    }
    template <class F>
    F get(const char* name) const {
        return reinterpret_cast<F>(dlsym(handle, name));
    }
};

fs::path make_store() {
    // One folder per test: ctest -j runs the tests side by side.
    const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
    const fs::path root = fs::temp_directory_path() / (std::string("ogccdb_runtime_shared_test_") + test->name());
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);
    const cdb13::Geocell cell{47, 8};
    for (int lod = cdb13::kMinLod; lod <= -6; ++lod) {
        const int n = cdb13::raster_size(lod);
        store.write_elevation({{cell, lod, 0, 0}, std::vector<float>(static_cast<std::size_t>(n) * n, 500.0f)});
        store.write_imagery({{cell, lod, 0, 0}, cdb13::kYearlyVsti, 3,
                             std::vector<std::uint8_t>(static_cast<std::size_t>(n) * n * 3, 120)});
    }
    return root;
}

}  // namespace

TEST(SharedLibrary, ExportsOnlyTheCApi) {
    Library lib;
    ASSERT_NE(lib.handle, nullptr) << dlerror();
    for (const char* name : {"ogccdb_rt_default_options", "ogccdb_rt_open", "ogccdb_rt_close", "ogccdb_rt_last_error",
                             "ogccdb_rt_update", "ogccdb_rt_get_tile", "ogccdb_rt_get_stats", "ogccdb_rt_wait_idle",
                             "ogccdb_rt_extent", "ogccdb_rt_set_option", "ogccdb_rt_geodetic_to_ecef", "ogccdb_rt_ecef_to_geodetic",
                             "ogccdb_rt_default_model_options", "ogccdb_rt_default_model_view", "ogccdb_rt_models_open",
                             "ogccdb_rt_models_close", "ogccdb_rt_models_any", "ogccdb_rt_models_update",
                             "ogccdb_rt_models_get_instance", "ogccdb_rt_models_get_mesh", "ogccdb_rt_models_get_texture",
                             "ogccdb_rt_models_get_stats", "ogccdb_rt_models_wait_idle"}) {
        EXPECT_NE(dlsym(lib.handle, name), nullptr) << name;
    }
    // A C++ function of the runtime and one of the standard library stay hidden.
    EXPECT_EQ(dlsym(lib.handle, "_ZN6ogccdb7runtime16geodetic_to_ecefERKNS0_8GeodeticE"), nullptr);
    EXPECT_EQ(dlsym(lib.handle, "_ZN6ogccdb5cdb135Store4openERKNSt10filesystem7__cxx114pathE"), nullptr);
}

TEST(SharedLibrary, StreamsAStore) {
    Library lib;
    ASSERT_NE(lib.handle, nullptr) << dlerror();
    const auto open = lib.get<decltype(&ogccdb_rt_open)>("ogccdb_rt_open");
    const auto close = lib.get<decltype(&ogccdb_rt_close)>("ogccdb_rt_close");
    const auto last_error = lib.get<decltype(&ogccdb_rt_last_error)>("ogccdb_rt_last_error");
    const auto update = lib.get<decltype(&ogccdb_rt_update)>("ogccdb_rt_update");
    const auto get_tile = lib.get<decltype(&ogccdb_rt_get_tile)>("ogccdb_rt_get_tile");
    const auto wait_idle = lib.get<decltype(&ogccdb_rt_wait_idle)>("ogccdb_rt_wait_idle");
    const auto extent = lib.get<decltype(&ogccdb_rt_extent)>("ogccdb_rt_extent");
    const auto to_ecef = lib.get<decltype(&ogccdb_rt_geodetic_to_ecef)>("ogccdb_rt_geodetic_to_ecef");

    EXPECT_EQ(open("/nonexistent/cdb", nullptr), nullptr);
    EXPECT_NE(std::string(last_error()), "");

    const fs::path root = make_store();
    ogccdb_rt_terrain* t = open(root.string().c_str(), nullptr);
    ASSERT_NE(t, nullptr) << last_error();

    double s = 0, w = 0, n = 0, e = 0;
    ASSERT_EQ(extent(t, &s, &w, &n, &e), 0);
    EXPECT_DOUBLE_EQ(s, 47.0);
    EXPECT_DOUBLE_EQ(e, 9.0);

    // Looking straight down on the geocell from 60 km.
    ogccdb_rt_camera cam{};
    to_ecef(47.5, 8.5, 60000.0, cam.position);
    double ground[3], north[3];
    to_ecef(47.5, 8.5, 0.0, ground);
    to_ecef(47.6, 8.5, 0.0, north);
    for (int i = 0; i < 3; ++i) {
        cam.direction[i] = ground[i] - cam.position[i];
        cam.up[i] = north[i] - ground[i];
    }
    cam.fov_y = 0.8;
    cam.aspect = 1.0;
    cam.viewport_height = 800;
    cam.near_plane = 1.0;
    cam.far_plane = 2.0e7;

    int drawn = 0;
    for (int frame = 0; frame < 20; ++frame) {
        drawn = update(t, &cam);
        ASSERT_GE(drawn, 0) << last_error();
        wait_idle(t);
    }
    ASSERT_GT(drawn, 0);
    int finest = -100;
    for (int i = 0; i < drawn; ++i) {
        ogccdb_rt_tile tile{};
        ASSERT_EQ(get_tile(t, i, &tile), 0);
        EXPECT_EQ(tile.geocell_lat, 47);
        EXPECT_GT(tile.vertex_count, 0);
        EXPECT_GT(tile.index_count, 0);
        EXPECT_EQ(tile.index_count % 3, 0);
        EXPECT_NEAR(tile.max_height, 500.0f, 1e-3f);
        ASSERT_GT(tile.image_width, 0);
        EXPECT_EQ(tile.image_rgb[0], 120);
        finest = std::max(finest, tile.lod);
    }
    EXPECT_GE(finest, -6);
    ogccdb_rt_tile none{};
    EXPECT_EQ(get_tile(t, drawn, &none), -1);
    close(t);
}

TEST(SharedLibrary, StreamsModelsAndNetworks) {
    Library lib;
    ASSERT_NE(lib.handle, nullptr) << dlerror();
    const auto open = lib.get<decltype(&ogccdb_rt_open)>("ogccdb_rt_open");
    const auto close = lib.get<decltype(&ogccdb_rt_close)>("ogccdb_rt_close");
    const auto last_error = lib.get<decltype(&ogccdb_rt_last_error)>("ogccdb_rt_last_error");
    const auto to_ecef = lib.get<decltype(&ogccdb_rt_geodetic_to_ecef)>("ogccdb_rt_geodetic_to_ecef");
    const auto models_open = lib.get<decltype(&ogccdb_rt_models_open)>("ogccdb_rt_models_open");
    const auto models_close = lib.get<decltype(&ogccdb_rt_models_close)>("ogccdb_rt_models_close");
    const auto any = lib.get<decltype(&ogccdb_rt_models_any)>("ogccdb_rt_models_any");
    const auto default_view = lib.get<decltype(&ogccdb_rt_default_model_view)>("ogccdb_rt_default_model_view");
    const auto update = lib.get<decltype(&ogccdb_rt_models_update)>("ogccdb_rt_models_update");
    const auto get_instance = lib.get<decltype(&ogccdb_rt_models_get_instance)>("ogccdb_rt_models_get_instance");
    const auto get_mesh = lib.get<decltype(&ogccdb_rt_models_get_mesh)>("ogccdb_rt_models_get_mesh");
    const auto get_texture = lib.get<decltype(&ogccdb_rt_models_get_texture)>("ogccdb_rt_models_get_texture");
    const auto stats = lib.get<decltype(&ogccdb_rt_models_get_stats)>("ogccdb_rt_models_get_stats");
    const auto wait_idle = lib.get<decltype(&ogccdb_rt_models_wait_idle)>("ogccdb_rt_models_wait_idle");

    // The flat store (500 m) with two copies of a building and a road.
    const fs::path root = make_store();
    const auto attr = [](const char* name) { return cdb13::find_cdb_attribute(name)->field(); };
    constexpr double lat = 47.5001, lon = 8.5001;
    const cdb13::GeneratedModel box = cdb13::extruded_building("Box1", {{0, 0}, {20, 0}, {20, 10}, {0, 10}}, 6.0);
    const auto tile = *cdb13::tile_from_latlon(lat, lon, 2);
    cdb13::write_gsmodel_tile(root, tile, {{{"AL015", 0, "Box1"}, box.model}});
    cdb13::Store store = cdb13::Store::open(root);
    cdb13::VectorTile points;
    points.tile = tile;
    points.component = {cdb13::kGSFeature, 1, cdb13::FeatureKind::point};
    points.fields = {attr("CNAM")};
    points.class_fields = {attr("CNAM"), attr("FACC"), attr("FSC"), attr("MODL")};
    points.classes = {{std::string("C1"), std::string("AL015"), std::int64_t{0}, std::string("Box1")}};
    for (const double east : {0.0, 0.0004}) {
        cdb13::VectorFeature f;
        f.points = {{lon + east, lat, 0.0}};
        f.values = {std::string("C1")};
        points.features.push_back(f);
    }
    store.write_vector(points);
    cdb13::VectorTile road;
    road.tile = tile;
    road.component = {cdb13::kRoadNetwork, 2, cdb13::FeatureKind::lineal};
    road.fields = {attr("CNAM")};
    cdb13::VectorFeature line;
    line.lines = {{{lon, lat + 0.0003, 0.0}, {lon + 0.001, lat + 0.0003, 0.0}}};
    line.values = {std::string()};
    road.features = {line};
    store.write_vector(road);

    EXPECT_EQ(models_open(nullptr, nullptr), nullptr);
    ogccdb_rt_terrain* t = open(root.string().c_str(), nullptr);
    ASSERT_NE(t, nullptr) << last_error();
    ogccdb_rt_models* m = models_open(t, nullptr);
    ASSERT_NE(m, nullptr) << last_error();
    close(t);  // the models keep the heights they stand on
    EXPECT_EQ(any(m), 1);

    ogccdb_rt_camera cam{};
    to_ecef(lat, lon, 700.0, cam.position);
    double ground[3], north[3];
    to_ecef(lat, lon, 0.0, ground);
    to_ecef(lat + 0.1, lon, 0.0, north);
    for (int i = 0; i < 3; ++i) {
        cam.direction[i] = ground[i] - cam.position[i];
        cam.up[i] = north[i] - ground[i];
    }
    cam.fov_y = 1.0;
    cam.aspect = 1.0;
    cam.viewport_height = 800;
    cam.near_plane = 1.0;
    cam.far_plane = 2.0e7;
    ogccdb_rt_model_view view;
    default_view(&view);
    int n = 0;
    for (int frame = 0; frame < 20; ++frame) {
        n = update(m, &cam, &view);
        ASSERT_GE(n, 0) << last_error();
        wait_idle(m);
    }
    ASSERT_EQ(n, 3);
    ogccdb_rt_instance inst[3];
    for (int i = 0; i < 3; ++i) ASSERT_EQ(get_instance(m, i, &inst[i]), 0);
    EXPECT_GT(inst[0].draped, 0);  // the road
    EXPECT_EQ(inst[0].surface, 1);
    EXPECT_EQ(inst[1].surface, 0);
    EXPECT_EQ(inst[1].draped, 0);
    EXPECT_EQ(inst[1].mesh_id, inst[2].mesh_id);  // one mesh, placed twice
    EXPECT_NE(inst[1].id, inst[2].id);
    EXPECT_NE(inst[0].mesh_id, inst[1].mesh_id);
    double foot[3];
    to_ecef(lat, lon, 500.0, foot);
    for (int i = 0; i < 3; ++i) EXPECT_NEAR(inst[1].position[i], foot[i], 0.01);
    ogccdb_rt_mesh mesh{};
    ASSERT_EQ(get_mesh(m, 1, &mesh), 0);
    EXPECT_EQ(mesh.id, inst[1].mesh_id);
    EXPECT_GE(mesh.index_count, 30);
    int covered = 0;
    for (int b = 0; b < mesh.batch_count; ++b) covered += static_cast<int>(mesh.batches[b].index_count);
    EXPECT_EQ(covered, mesh.index_count);
    ogccdb_rt_texture texture{};
    EXPECT_EQ(get_texture(m, 1, 0, &texture), -1);  // the box has none
    EXPECT_EQ(get_mesh(m, 3, &mesh), -1);
    ogccdb_rt_model_stats s{};
    stats(m, &s);
    EXPECT_EQ(s.instances, 3u);
    EXPECT_EQ(s.network_tiles, 1u);
    EXPECT_EQ(s.failed_total, 0u);

    // Looking up, only the road stays listed.
    ogccdb_rt_camera away = cam;
    for (double& v : away.direction) v = -v;
    ASSERT_EQ(update(m, &away, &view), 1);
    ogccdb_rt_instance kept{};
    ASSERT_EQ(get_instance(m, 0, &kept), 0);
    EXPECT_EQ(kept.id, inst[0].id);

    // Numbers survive an update; without networks the road goes.
    view.networks = 0;
    ASSERT_EQ(update(m, &cam, &view), 2);
    ogccdb_rt_instance again{};
    ASSERT_EQ(get_instance(m, 0, &again), 0);
    EXPECT_EQ(again.mesh_id, inst[1].mesh_id);
    models_close(m);
}
