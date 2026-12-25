#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "ogccdb/cdb13/vector_attributes.hpp"
#include "ogccdb/runtime/geodesy.hpp"
#include "ogccdb/runtime/vector_mesh.hpp"

using namespace ogccdb;
using namespace ogccdb::runtime;

namespace {

constexpr double kLat = 10.5, kLon = 10.5;
constexpr double kMetre = 1.0 / 111195.0;  // degrees of latitude, close enough here

cdb13::FieldDef attr(const char* name) { return cdb13::find_cdb_attribute(name)->field(); }

cdb13::VectorTile tile_of(int dataset, cdb13::FeatureKind kind) {
    cdb13::VectorTile t;
    t.tile = *cdb13::tile_from_latlon(kLat, kLon, 4);
    t.component = {dataset, 2, kind};
    t.fields = {attr("CNAM"), attr("WGP"), attr("HGT")};
    return t;
}

/// A position east and north of (kLat, kLon), in metres.
cdb13::Position at(double east, double north, double z = 0.0) {
    return {kLon + east * kMetre / std::cos(kLat * kDegToRad), kLat + north * kMetre, z};
}

struct Vertex {
    double east, north, height;
};
std::vector<Vertex> vertices(const VectorMesh& v) {
    std::vector<Vertex> out;
    for (std::size_t i = 0; i < v.mesh.positions.size(); i += 3) {
        const Vec3d p = v.anchor + Vec3d{v.mesh.positions[i], v.mesh.positions[i + 1], v.mesh.positions[i + 2]};
        const Geodetic g = ecef_to_geodetic(p);
        out.push_back({(g.lon - kLon) / kMetre * std::cos(kLat * kDegToRad), (g.lat - kLat) / kMetre, g.height});
    }
    return out;
}

/// Area seen from above; triangles that face down count negative.
double area(const VectorMesh& v) {
    const auto p = vertices(v);
    double sum = 0;
    for (std::size_t i = 0; i < v.mesh.indices.size(); i += 3) {
        const Vertex &a = p[v.mesh.indices[i]], &b = p[v.mesh.indices[i + 1]], &c = p[v.mesh.indices[i + 2]];
        sum += 0.5 * ((b.east - a.east) * (c.north - a.north) - (c.east - a.east) * (b.north - a.north));
    }
    return sum;
}

std::optional<double> flat(double, double) { return 100.0; }

}  // namespace

TEST(VectorMesh, RoadIsARibbonOfItsWidth) {
    cdb13::VectorTile t = tile_of(cdb13::kRoadNetwork, cdb13::FeatureKind::lineal);
    cdb13::VectorFeature f;
    f.lines = {{at(0, 0), at(200, 0), at(200, 100)}};
    f.values = {std::string("R"), 10.0, {}};
    t.features = {f};
    const VectorMesh v = build_vector_mesh(t, flat, 20.0);
    // 300 m by 10 m, facing up; the miter joint keeps the area.
    EXPECT_NEAR(area(v), 3000.0, 15.0);
    EXPECT_EQ(v.mesh.batches.size(), 1u);
    EXPECT_EQ(v.mesh.batches[0].count, v.mesh.indices.size());
    for (const Vertex& p : vertices(v)) EXPECT_NEAR(p.height, 100.0, 0.01);
}

TEST(VectorMesh, LongSegmentsFollowTheTerrain) {
    cdb13::VectorTile t = tile_of(cdb13::kRailRoadNetwork, cdb13::FeatureKind::lineal);
    cdb13::VectorFeature f;
    f.lines = {{at(0, 0), at(1000, 0)}};
    f.values = {std::string("R"), {}, {}};
    t.features = {f};
    const auto hill = [](double, double lon) -> std::optional<double> {
        const double east = (lon - kLon) / kMetre * std::cos(kLat * kDegToRad);
        return 50.0 * std::exp(-std::pow((east - 500.0) / 100.0, 2));
    };
    double top = 0;
    const auto points = vertices(build_vector_mesh(t, hill, 20.0));
    EXPECT_EQ(points.size(), 2u * 51u);
    for (const Vertex& p : points) top = std::max(top, p.height);
    EXPECT_NEAR(top, 50.0, 0.5);
}

TEST(VectorMesh, ZIsAboveTheTerrainUnlessAbsolute) {
    cdb13::VectorTile t = tile_of(cdb13::kRoadNetwork, cdb13::FeatureKind::lineal);
    t.has_z = true;
    t.fields.push_back(attr("AHGT"));
    cdb13::VectorFeature f;
    f.lines = {{at(0, 0, 5.0), at(10, 0, 5.0)}};
    f.values = {std::string("R"), 4.0, {}, false};
    t.features = {f};
    EXPECT_NEAR(vertices(build_vector_mesh(t, flat, 20.0)).front().height, 105.0, 0.01);
    t.features[0].values.back() = true;
    EXPECT_NEAR(vertices(build_vector_mesh(t, flat, 20.0)).front().height, 5.0, 0.01);
}

TEST(VectorMesh, LakeKeepsItsIsland) {
    cdb13::VectorTile t = tile_of(cdb13::kHydrographyNetwork, cdb13::FeatureKind::polygon);
    cdb13::VectorFeature f;
    cdb13::Polygon p;
    // An L of 100 x 100 less 50 x 50, with a 20 x 20 hole.
    p.outer = {at(0, 0), at(0, 100), at(50, 100), at(50, 50), at(100, 50), at(100, 0), at(0, 0)};
    p.holes = {{at(10, 10), at(30, 10), at(30, 30), at(10, 30), at(10, 10)}};
    f.polygons = {p};
    f.values = {std::string("L"), {}, {}};
    t.features = {f};
    const VectorMesh v = build_vector_mesh(t, flat, 15.0);
    EXPECT_NEAR(area(v), 10000.0 - 2500.0 - 400.0, 20.0);
    for (std::size_t i = 0; i < v.mesh.indices.size(); i += 3) {
        const auto q = vertices(v);
        const Vertex &a = q[v.mesh.indices[i]], &b = q[v.mesh.indices[i + 1]], &c = q[v.mesh.indices[i + 2]];
        const double e = (a.east + b.east + c.east) / 3, n = (a.north + b.north + c.north) / 3;
        EXPECT_FALSE(e > 10.1 && e < 29.9 && n > 10.1 && n < 29.9) << e << " " << n;
        EXPECT_FALSE(e > 50.1 && n > 50.1) << e << " " << n;
    }
}

TEST(VectorMesh, PowerLineHangsAtItsHeight) {
    cdb13::VectorTile t = tile_of(cdb13::kPowerLineNetwork, cdb13::FeatureKind::lineal);
    cdb13::VectorFeature f;
    f.lines = {{at(0, 0), at(300, 0)}};
    f.values = {std::string("P"), 8.0, 25.0};
    t.features = {f};
    double low = 1e9, high = -1e9, south = 1e9, north = -1e9;
    for (const Vertex& p : vertices(build_vector_mesh(t, flat, 20.0))) {
        low = std::min(low, p.height), high = std::max(high, p.height);
        south = std::min(south, p.north), north = std::max(north, p.north);
    }
    EXPECT_NEAR(low, 100.0, 0.01);          // foot of the posts
    EXPECT_NEAR(high, 125.0, 0.2);          // wires
    EXPECT_NEAR(north - south, 8.0, 0.6);  // two wires, WGP apart
}

TEST(VectorMesh, OddLinesGiveNothing) {
    cdb13::VectorTile t = tile_of(cdb13::kRoadNetwork, cdb13::FeatureKind::lineal);
    cdb13::VectorFeature f;
    f.lines = {{at(0, 0)}, {at(5, 5), at(5, 5)}, {}};
    f.values = {std::string("R"), {}, {}};
    t.features = {f};
    const VectorMesh v = build_vector_mesh(t, {}, 20.0);
    EXPECT_TRUE(v.mesh.indices.empty());
    EXPECT_TRUE(v.mesh.batches.empty());
}
