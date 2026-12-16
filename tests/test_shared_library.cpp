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
#include "ogccdb/cdb13/store.hpp"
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
                             "ogccdb_rt_extent", "ogccdb_rt_set_option", "ogccdb_rt_geodetic_to_ecef", "ogccdb_rt_ecef_to_geodetic"}) {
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
