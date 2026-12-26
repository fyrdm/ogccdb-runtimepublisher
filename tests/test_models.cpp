#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <filesystem>
#include <map>
#include <utility>

#include "ogccdb/cdb13/model_archive.hpp"
#include "ogccdb/cdb13/model_gen.hpp"
#include "ogccdb/cdb13/model_path.hpp"
#include "ogccdb/cdb13/tile_path.hpp"
#include "ogccdb/cdb13/model_store.hpp"
#include "ogccdb/cdb13/store.hpp"
#include "ogccdb/cdb13/vector.hpp"
#include "ogccdb/cdb13/vector_attributes.hpp"
#include "ogccdb/runtime/geodesy.hpp"
#include "ogccdb/runtime/model_mesh.hpp"
#include "ogccdb/runtime/models.hpp"

using namespace ogccdb;
using namespace ogccdb::runtime;
namespace fs = std::filesystem;

namespace {

cdb13::FieldDef attr(const char* name) { return cdb13::find_cdb_attribute(name)->field(); }

// Building point (AO1 90: the model's Y axis points east) and a tree point, both
// 20 m from the camera used below.
constexpr double kLat = 10.5, kLon = 10.5;

fs::path make_store(const std::string& name) {
    const fs::path root = fs::temp_directory_path() / ("ogccdb_models_" + name);
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);

    // A geospecific building: model in the archive of the tile at MLOD 2.
    const cdb13::GeneratedModel b = cdb13::extruded_building("Box1", {{0, 0}, {20, 0}, {20, 10}, {0, 10}}, 6.0);
    const auto tile2 = *cdb13::tile_from_latlon(kLat, kLon, 2);
    cdb13::write_gsmodel_tile(root, tile2, {{{"AL015", 0, "Box1"}, b.model}});

    cdb13::VectorTile gs;
    gs.tile = *cdb13::tile_from_latlon(kLat, kLon, 3);
    gs.component = {cdb13::kGSFeature, 1, cdb13::FeatureKind::point};
    gs.has_z = true;
    gs.fields = {attr("CNAM"), attr("AO1")};
    gs.class_fields = {attr("CNAM"), attr("FACC"), attr("FSC"), attr("MODL"), attr("MLOD")};
    gs.classes = {{std::string("C1"), std::string("AL015"), std::int64_t{0}, std::string("Box1"), std::int64_t{2}}};
    cdb13::VectorFeature f;
    f.points = {{kLon, kLat, 0.0}};
    f.values = {std::string("C1"), 90.0};
    gs.features = {f};
    store.write_vector(gs);

    // A geotypical tree from the library, found by its class row.
    const cdb13::GeneratedModel t = cdb13::simple_tree("Tree08", 8.0, 4.0);
    cdb13::write_gtmodel(root, {"EC030", 0, "Tree08"}, *cdb13::known_feature_folders("EC030"), t.model,
                         t.significant_size);
    cdb13::VectorTile gt;
    gt.tile = *cdb13::tile_from_latlon(kLat, kLon, 4);
    gt.component = {cdb13::kGTFeature, 2, cdb13::FeatureKind::point};
    gt.fields = {attr("CNAM"), attr("AO1")};
    gt.class_fields = {attr("CNAM"), attr("FACC"), attr("FSC"), attr("MODL")};
    gt.classes = {{std::string("T1"), std::string("EC030"), std::int64_t{0}, std::string("Tree08")}};
    cdb13::VectorFeature g;
    g.points = {{kLon + 0.0001, kLat, 0.0}};
    g.values = {std::string("T1"), 0.0};
    gt.features = {g};
    store.write_vector(gt);
    return root;
}

Camera camera_near(double east_m, double height = 40.0) {
    Camera c;
    const Vec3d at = geodetic_to_ecef({kLat, kLon, height});
    c.position = at + local_east(kLat, kLon) * east_m;
    c.direction = -ellipsoid_up(kLat, kLon);
    c.up = local_north(kLat, kLon);
    c.aspect = 1.0;
    c.near_plane = 1.0;
    c.far_plane = 1.0e5;
    return c;
}

// A 2 x 2 verbatim RGB image file, all texels (r, g, b).
std::vector<std::uint8_t> rgb_file(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    std::vector<std::uint8_t> f(512, 0);
    f[0] = 0x01;
    f[1] = 0xDA;  // magic 474
    f[3] = 1;     // 1 byte per channel
    f[5] = 3;     // dimension
    f[7] = 2;     // width
    f[9] = 2;     // height
    f[11] = 3;    // channels
    for (std::uint8_t c : {r, g, b}) f.insert(f.end(), 4, c);
    return f;
}

// One triangle with texture coordinates, its face naming palette texture 0.
openflight::Model textured_triangle(const std::string& texture_path) {
    openflight::Model m;
    for (const auto& xy : {std::array<double, 2>{0, 0}, {1, 0}, {0, 1}}) {
        openflight::Vertex v;
        v.x = xy[0];
        v.y = xy[1];
        v.uv = std::array<float, 2>{float(xy[0]), float(xy[1])};
        m.vertices.push_back(v);
    }
    m.textures = {{texture_path, 0}};
    openflight::Node obj;
    obj.kind = openflight::Node::Kind::object;
    openflight::Face f;
    f.vertices = {0, 1, 2};
    f.texture = 0;
    obj.faces = {f};
    m.nodes = {openflight::make_zone("Box1", {0, 0, 0, 1, 1, 0})};
    m.nodes[0].children = {obj};
    return m;
}

void settle(ModelLayer& layer, const Camera& cam, const ModelView& view) {
    for (int i = 0; i < 40; ++i) {
        layer.update(cam, view);
        layer.wait_idle();
    }
}

}  // namespace

TEST(ModelMesh, BuildingBecomesTriangles) {
    const cdb13::GeneratedModel b = cdb13::extruded_building("Box1", {{0, 0}, {20, 0}, {20, 10}, {0, 10}}, 6.0);
    const ModelMesh m = build_model_mesh(b.model);
    // 4 walls and a roof are 5 quads; the floor is not drawn: 10 triangles at least.
    EXPECT_GE(m.indices.size(), 30u);
    EXPECT_EQ(m.positions.size(), m.normals.size());
    EXPECT_EQ(m.positions.size() / 3 * 4, m.colors.size());
    float top = -1e9f;
    for (std::size_t i = 2; i < m.positions.size(); i += 3) top = std::max(top, m.positions[i]);
    EXPECT_NEAR(top, 6.0f, 1e-4f);
    for (std::size_t i = 0; i < m.normals.size(); i += 3) {
        const float l = std::sqrt(m.normals[i] * m.normals[i] + m.normals[i + 1] * m.normals[i + 1] +
                                  m.normals[i + 2] * m.normals[i + 2]);
        EXPECT_NEAR(l, 1.0f, 1e-4f);
    }
    EXPECT_GT(m.radius, 6.0f);
}

TEST(ModelMesh, EmptyModelGivesEmptyMesh) {
    openflight::Model empty;
    EXPECT_TRUE(build_model_mesh(empty).indices.empty());
}

TEST(Models, PlacesBuildingAndTree) {
    const fs::path root = make_store("place");
    ModelLayerOptions o;
    o.worker_threads = 2;
    ModelLayer layer(root, [](double, double) { return std::optional<double>(100.0); }, o);
    ASSERT_TRUE(layer.has_models());
    ModelView view;
    view.far_distance = 2000;
    const Camera cam = camera_near(0.0, 200.0);
    settle(layer, cam, view);
    const auto& list = layer.update(cam, view);
    ASSERT_EQ(list.size(), 2u) << layer.stats().last_error;
    EXPECT_EQ(layer.stats().failed_total, 0u);

    // Both sit on the terrain (100 m), 100 m under the camera.
    const ModelInstance* building = nullptr;
    for (const ModelInstance& i : list) {
        const Geodetic g = ecef_to_geodetic(i.position);
        EXPECT_NEAR(g.height, 100.0, 0.01);
        EXPECT_GT(i.mesh->indices.size(), 0u);
        if (std::abs(g.lon - kLon) < 1e-9) building = &i;
    }
    ASSERT_NE(building, nullptr);
    // AO1 90 turns the model's Y axis (north) to east.
    const Vec3d east = local_east(kLat, kLon), north = local_north(kLat, kLon);
    const Vec3d y{building->axes[3], building->axes[4], building->axes[5]};
    EXPECT_GT(dot(y, east), 0.999);
    EXPECT_NEAR(dot(y, north), 0.0, 1e-3);
    const Vec3d z{building->axes[6], building->axes[7], building->axes[8]};
    EXPECT_GT(dot(z, ellipsoid_up(kLat, kLon)), 0.999);
    // nearest first
    EXPECT_LE(list[0].distance, list[1].distance);
}

TEST(Models, NearAndFarLimitTheRange) {
    const fs::path root = make_store("range");
    ModelLayer layer(root);
    ModelView view;
    view.far_distance = 2000;
    const Camera cam = camera_near(0.0);
    settle(layer, cam, view);
    ASSERT_EQ(layer.update(cam, view).size(), 2u);
    // The camera is 40 m up; the building is 40 m below, the tree 40 m below and 11 m east.
    view.near_distance = 41;
    EXPECT_EQ(layer.update(cam, view).size(), 1u);
    view.near_distance = 0;
    view.far_distance = 30;
    EXPECT_EQ(layer.update(cam, view).size(), 0u);
    view.far_distance = 2000;
    view.geotypical = false;
    EXPECT_EQ(layer.update(cam, view).size(), 1u);
    view.geospecific = false;
    EXPECT_EQ(layer.update(cam, view).size(), 0u);
    view.geospecific = view.geotypical = true;
    view.max_instances = 1;
    EXPECT_EQ(layer.update(cam, view).size(), 1u);
}

TEST(Models, MissingModelCountsAsFailedNotCrash) {
    const fs::path root = make_store("missing");
    fs::remove_all(root / "GTModel");
    ModelLayer layer(root);
    ModelView view;
    const Camera cam = camera_near(0.0);
    settle(layer, cam, view);
    EXPECT_EQ(layer.update(cam, view).size(), 1u);  // the building only
    EXPECT_GE(layer.stats().failed_total, 1u);
}

TEST(Models, StoreWithoutVectorsHasNoModels) {
    const fs::path root = fs::temp_directory_path() / "ogccdb_models_empty";
    fs::remove_all(root);
    cdb13::Store::create(root);
    ModelLayer layer(root);
    EXPECT_FALSE(layer.has_models());
    EXPECT_TRUE(layer.update(camera_near(0), {}).empty());
}

TEST(ModelMesh, BlackFacesGetANeutralColour) {
    // A face whose packed colour is black (it colours from a palette or a texture)
    // must not come out black.
    openflight::Model m;
    for (const auto& xy : {std::array<double, 2>{0, 0}, {1, 0}, {0, 1}}) {
        openflight::Vertex v;
        v.x = xy[0];
        v.y = xy[1];
        m.vertices.push_back(v);
    }
    openflight::Node obj;
    obj.kind = openflight::Node::Kind::object;
    openflight::Face f;
    f.vertices = {0, 1, 2};
    f.color = {0, 0, 0, 255};
    obj.faces = {f};
    m.nodes = {obj};
    const ModelMesh mesh = build_model_mesh(m);
    ASSERT_EQ(mesh.indices.size(), 3u);
    EXPECT_GT(int(mesh.colors[0]) + mesh.colors[1] + mesh.colors[2], 300);
}

// Textured faces are grouped per texture; a texture that cannot be loaded
// leaves its faces untextured with a neutral colour, and is counted.
TEST(ModelMesh, TexturedFacesFormBatches) {
    openflight::Model m = textured_triangle("tex/a.rgb");
    m.textures.push_back({"tex/missing.rgb", 1});
    openflight::Node& obj = m.nodes[0].children[0];
    openflight::Face plain = obj.faces[0];
    plain.texture = -1;
    plain.color = {10, 200, 30, 255};
    openflight::Face missing = obj.faces[0];
    missing.texture = 1;
    missing.color = {255, 255, 255, 255};
    obj.faces.push_back(plain);
    obj.faces.push_back(missing);

    auto img = std::make_shared<MeshTexture>();
    img->width = img->height = 1;
    img->rgba = {1, 2, 3, 255};
    std::vector<std::string> asked;
    const TextureLoader load = [&](const std::string& p) -> std::shared_ptr<const MeshTexture> {
        asked.push_back(p);
        return p == "tex/a.rgb" ? img : nullptr;
    };
    const ModelMesh mesh = build_model_mesh(m, {}, load);
    EXPECT_EQ(asked, (std::vector<std::string>{"tex/a.rgb", "tex/missing.rgb"}));
    ASSERT_EQ(mesh.textures.size(), 1u);
    EXPECT_EQ(mesh.textures[0].get(), img.get());
    EXPECT_EQ(mesh.textured_faces, 2);
    EXPECT_EQ(mesh.missing_textures, 1);
    ASSERT_EQ(mesh.batches.size(), 2u);
    EXPECT_EQ(mesh.batches[0].texture, -1);
    EXPECT_EQ(mesh.batches[0].count, 6u);  // the plain and the missing one
    EXPECT_EQ(mesh.batches[1].texture, 0);
    EXPECT_EQ(mesh.batches[1].first, 6u);
    EXPECT_EQ(mesh.batches[1].count, 3u);
    ASSERT_EQ(mesh.uvs.size(), mesh.positions.size() / 3 * 2);
    EXPECT_EQ(mesh.uvs[2], 1.0f);  // second vertex of the textured face: u = 1
    // Textured: white; plain: its own colour; missing texture, white: neutral.
    EXPECT_EQ(mesh.colors[0], 255);
    EXPECT_EQ(mesh.colors[12 + 1], 200);
    EXPECT_LT(mesh.colors[24], 200);

    // Baked: one batch, no textures, the textured face takes the texture's average.
    const ModelMesh baked = build_model_mesh(m, {}, load, 0.0, true);
    EXPECT_TRUE(baked.textures.empty());
    ASSERT_EQ(baked.batches.size(), 1u);
    EXPECT_EQ(baked.batches[0].texture, -1);
    EXPECT_EQ(baked.colors[0], 1);
    EXPECT_EQ(baked.colors[2], 3);

    // In face order: the textured face first, then the two untextured ones.
    const ModelMesh ordered = build_model_mesh(m, {}, load, 0.0, false, true);
    ASSERT_EQ(ordered.batches.size(), 2u);
    EXPECT_EQ(ordered.batches[0].texture, 0);
    EXPECT_EQ(ordered.batches[0].count, 3u);
    EXPECT_EQ(ordered.batches[1].texture, -1);
    EXPECT_EQ(ordered.batches[1].first, 3u);
    EXPECT_EQ(ordered.batches[1].count, 6u);

    // A higher relative priority goes last, whatever its place in the file.
    obj.faces[0].priority = 1;
    const ModelMesh layered = build_model_mesh(m, {}, load, 0.0, false, true);
    ASSERT_EQ(layered.batches.size(), 2u);
    EXPECT_EQ(layered.batches[0].texture, -1);
    EXPECT_EQ(layered.batches[1].texture, 0);
    EXPECT_EQ(layered.batches[1].first, 6u);
}

// Vertex colours count only in light modes 1 and 3; a face without a colour is neutral.
TEST(ModelMesh, LightModeAndNoColour) {
    openflight::Model m = textured_triangle("unused.rgb");
    for (auto& v : m.vertices) v.color = openflight::Color{0, 0, 250, 255};
    openflight::Face& f = m.nodes[0].children[0].faces[0];
    f.texture = -1;
    f.color = {250, 0, 0, 255};
    EXPECT_EQ(build_model_mesh(m).colors[0], 250);  // light mode 0: face colour
    f.light_mode = 1;
    EXPECT_EQ(build_model_mesh(m).colors[2], 250);  // vertex colour
    f.light_mode = 0;
    f.has_color = false;
    const ModelMesh n = build_model_mesh(m);
    EXPECT_NE(n.colors[0], 250);
    EXPECT_GT(int(n.colors[0]) + n.colors[1] + n.colors[2], 300);
}

// A geospecific model finds its texture in the 301 archive of the tile its
// palette names, the path relative to the model's archive folder.
TEST(Models, LoadsGeospecificTexture) {
    const fs::path root = make_store("texture");
    const auto tile2 = *cdb13::tile_from_latlon(kLat, kLon, 2);
    cdb13::TileFile tex;
    tex.tile = tile2;
    tex.dataset = cdb13::kGSModelTexture;
    tex.extension = "rgb";
    const std::string name = cdb13::gsmodel_texture_file_name(tex, "Brick");
    cdb13::TileFile zip = tex;
    zip.extension = "zip";
    cdb13::write_model_archive(root / cdb13::relative_path(zip), {{name, rgb_file(200, 100, 50)}});
    const std::string palette =
        "../../../301_GSModelTexture/L02/U" + std::to_string(tile2.u) + "/" + name;
    cdb13::write_gsmodel_tile(root, tile2, {{{"AL015", 0, "Box1"}, textured_triangle(palette)}});

    ModelLayer layer(root, [](double, double) { return std::optional<double>(100.0); });
    ModelView view;
    view.far_distance = 2000;
    view.geotypical = false;
    const Camera cam = camera_near(0.0, 200.0);
    settle(layer, cam, view);
    const auto& list = layer.update(cam, view);
    ASSERT_EQ(list.size(), 1u) << layer.stats().last_error;
    const ModelMesh& mesh = *list[0].mesh;
    EXPECT_EQ(mesh.missing_textures, 0);
    ASSERT_EQ(mesh.textures.size(), 1u);
    EXPECT_EQ(mesh.textures[0]->width, 2);
    EXPECT_EQ(mesh.textures[0]->rgba[0], 200);
    EXPECT_EQ(mesh.textures[0]->rgba[2], 50);
    EXPECT_EQ(layer.stats().textures, 1u);
}

// Too small on screen, or out of view: neither loaded nor drawn.
TEST(Models, OnlyVisibleModelsAreLoaded) {
    const fs::path root = make_store("visible");
    ModelLayer layer(root);
    ModelView view;
    view.far_distance = 1.0e6;
    view.min_pixels = 1.0e5;  // nothing is that big
    const Camera cam = camera_near(0.0);
    settle(layer, cam, view);
    EXPECT_TRUE(layer.update(cam, view).empty());
    EXPECT_EQ(layer.stats().meshes, 0u);
    // Looking up, away from the models.
    Camera up = cam;
    up.direction = ellipsoid_up(kLat, kLon);
    view.min_pixels = 2.0;
    settle(layer, up, view);
    EXPECT_TRUE(layer.update(up, view).empty());
    EXPECT_EQ(layer.stats().meshes, 0u);
    settle(layer, cam, view);
    EXPECT_EQ(layer.update(cam, view).size(), 2u);
}

// With a size limit, the coarsest LOD whose Significant Size is under it.
TEST(ModelMesh, LodBySignificantSize) {
    openflight::Model m = textured_triangle("unused.rgb");
    openflight::Node fine = m.nodes[0].children[0];
    openflight::Node coarse = fine;
    coarse.faces.push_back(coarse.faces[0]);  // told apart by the face count
    openflight::Node lod_fine, lod_coarse;
    lod_fine.kind = lod_coarse.kind = openflight::Node::Kind::lod;
    lod_fine.significant_size = 1.0;
    lod_fine.switch_out = 0;
    lod_coarse.significant_size = 8.0;
    lod_coarse.switch_out = 100;
    lod_fine.children = {fine};
    lod_coarse.children = {coarse};
    m.nodes[0].children = {lod_fine, lod_coarse};
    EXPECT_EQ(build_model_mesh(m).indices.size(), 3u);                   // closest: fine
    EXPECT_EQ(build_model_mesh(m, {}, {}, 10.0).indices.size(), 6u);     // far: coarse
    EXPECT_EQ(build_model_mesh(m, {}, {}, 4.0).indices.size(), 3u);      // middle: fine
    EXPECT_EQ(build_model_mesh(m, {}, {}, 0.5).indices.size(), 3u);      // none fits: finest
}

// A tiled 2D model (dataset 310) with vertices as degree offsets from the
// tile's south-west corner is laid on the terrain.
TEST(Models, TiledTwoDModelLiesOnTheTerrain) {
    const fs::path root = make_store("t2d");
    cdb13::TileFile f;
    f.tile = *cdb13::tile_from_latlon(kLat, kLon, 2);
    f.dataset = cdb13::kT2DModelGeometry;
    f.extension = "flt";
    const cdb13::GeoExtent e = cdb13::extent(f.tile);
    openflight::Model m = textured_triangle("none.rgb");
    m.textures.clear();
    m.nodes[0].children[0].faces[0].texture = -1;
    // A triangle around the camera's spot, in offsets from the corner.
    const double x0 = kLon - e.west, y0 = kLat - e.south;
    m.vertices[0].x = x0 - 0.001, m.vertices[0].y = y0 - 0.001;
    m.vertices[1].x = x0 + 0.001, m.vertices[1].y = y0 - 0.001;
    m.vertices[2].x = x0, m.vertices[2].y = y0 + 0.001;
    const fs::path path = root / cdb13::relative_path(f);
    fs::create_directories(path.parent_path());
    openflight::write_openflight(path, m);

    ModelLayer layer(root, [](double, double) { return std::optional<double>(100.0); });
    ModelView view;
    view.geospecific = view.geotypical = false;
    view.far_distance = 5000;
    const Camera cam = camera_near(0.0, 600.0);
    settle(layer, cam, view);
    const auto& list = layer.update(cam, view);
    ASSERT_EQ(list.size(), 1u) << layer.stats().last_error;
    EXPECT_EQ(layer.stats().tiled_2d, 1u);
    const ModelMesh& mesh = *list[0].mesh;
    // The triangle is cut into pieces of at most 30 m, joined and covering the same area.
    ASSERT_GT(mesh.positions.size(), 9u);
    EXPECT_EQ(mesh.positions.size() / 3 * 2, mesh.uvs.size());
    ASSERT_EQ(mesh.batches.size(), 1u);
    EXPECT_EQ(mesh.batches[0].count, mesh.indices.size());
    const auto corner = [&](std::size_t i) {
        const std::size_t at = mesh.indices[i] * std::size_t{3};
        return Vec3d{mesh.positions[at], mesh.positions[at + 1], mesh.positions[at + 2]};
    };
    double area = 0.0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        area += length(cross(corner(i + 1) - corner(i), corner(i + 2) - corner(i))) / 2;
        for (std::size_t k = 0; k < 3; ++k) {
            const std::uint32_t a = mesh.indices[i + k], b = mesh.indices[i + (k + 1) % 3];
            EXPECT_LE(length(corner(i + k) - corner(i + (k + 1) % 3)), 31.0);
            ++edges[{std::min(a, b), std::max(a, b)}];
        }
    }
    EXPECT_NEAR(area, 0.5 * 0.002 * 0.002 * 110600.0 * 109450.0, 200.0);
    double rim = 0.0;  // edges of one triangle only: the outline, no gaps inside
    for (const auto& [edge, count] : edges) {
        EXPECT_LE(count, 2);
        if (count != 1) continue;
        const auto at = [&](std::uint32_t v) { return Vec3d{mesh.positions[v * 3], mesh.positions[v * 3 + 1], mesh.positions[v * 3 + 2]}; };
        rim += length(at(edge.first) - at(edge.second));
    }
    EXPECT_NEAR(rim, 219.0 + 2 * std::hypot(109.5, 221.2), 3.0);
    for (int v = 0; v < 3; ++v) {
        const Vec3d p = list[0].position + Vec3d{mesh.positions[v * 3], mesh.positions[v * 3 + 1], mesh.positions[v * 3 + 2]};
        const Geodetic g = ecef_to_geodetic(p);
        EXPECT_NEAR(g.height, 100.0, 0.05);
        EXPECT_NEAR(g.lat, kLat + (v == 2 ? 0.001 : -0.001), 1e-6);
    }
    view.tiled_2d = false;
    EXPECT_TRUE(layer.update(cam, view).empty());
}

// Light points: a runway edge light facing east (AO1 90) 0.2 m above the
// terrain, and a downtown light with no AO1, all round.
TEST(Models, LightPointsFromTheirType) {
    const fs::path root = fs::temp_directory_path() / "ogccdb_models_lights";
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);
    cdb13::VectorTile t;
    t.tile = *cdb13::tile_from_latlon(kLat, kLon, 3);
    t.component = {cdb13::kGSFeature, 4, cdb13::FeatureKind::point};
    t.has_z = true;
    t.fields = {attr("CNAM"), attr("AO1")};
    t.class_fields = {attr("CNAM"), attr("FACC"), attr("FSC"), attr("LTYP")};
    t.classes = {{std::string("E"), std::string("GB010"), std::int64_t{0}, std::int64_t{378}},
                 {std::string("D"), std::string("GB010"), std::int64_t{0}, std::int64_t{267}}};
    cdb13::VectorFeature edge, town;
    edge.points = {{kLon, kLat, 0.2}};
    edge.values = {std::string("E"), 90.0};
    town.points = {{kLon + 0.0002, kLat, 10.0}};
    town.values = {std::string("D"), cdb13::FieldValue{}};
    t.features = {edge, town};
    store.write_vector(t);

    ModelLayer layer(root, [](double, double) { return std::optional<double>(100.0); });
    ASSERT_TRUE(layer.has_models());
    ModelView view;
    const Camera cam = camera_near(0.0, 200.0);
    settle(layer, cam, view);
    layer.update(cam, view);
    const auto& lights = layer.lights();
    ASSERT_EQ(lights.size(), 2u) << layer.stats().last_error;
    EXPECT_EQ(layer.stats().lights, 2u);
    const LightInstance* e = nullptr;
    const LightInstance* d = nullptr;
    for (const LightInstance& l : lights) (std::abs(ecef_to_geodetic(l.position).lon - kLon) < 1e-9 ? e : d) = &l;
    ASSERT_TRUE(e && d);
    EXPECT_NEAR(ecef_to_geodetic(e->position).height, 100.2, 0.01);
    EXPECT_NEAR(ecef_to_geodetic(d->position).height, 110.0, 0.01);
    const Vec3d dir{e->direction[0], e->direction[1], e->direction[2]};
    EXPECT_GT(dot(dir, local_east(kLat, kLon)), 0.999);
    EXPECT_EQ(d->direction[0], 0.0f);
    EXPECT_LT(d->intensity, 1.0f);
    view.lights = false;
    layer.update(cam, view);
    EXPECT_TRUE(layer.lights().empty());
    fs::remove_all(root);
}

namespace {

// A marking lies on the pavement under it on uneven ground, although the two are
// cut into different triangles.
TEST(Models, MarkingsStayOnThePavement) {
    const fs::path root = make_store("t2d_markings");
    cdb13::TileFile f;
    f.tile = *cdb13::tile_from_latlon(kLat, kLon, 2);
    f.dataset = cdb13::kT2DModelGeometry;
    f.extension = "flt";
    const cdb13::GeoExtent e = cdb13::extent(f.tile);
    openflight::Model m = textured_triangle("none.rgb");
    m.textures.clear();
    m.nodes[0].children[0].faces[0].texture = -1;
    const double x0 = kLon - e.west, y0 = kLat - e.south;
    const double xs[6] = {0.0, 0.008, 0.004, 0.0037, 0.0049, 0.0042}, ys[6] = {0.001, 0.002, 0.008, 0.0029, 0.0044, 0.0053};
    m.vertices.resize(6, m.vertices[0]);
    for (std::size_t v = 0; v < 6; ++v) m.vertices[v].x = x0 + xs[v], m.vertices[v].y = y0 + ys[v], m.vertices[v].z = 0;
    auto& faces = m.nodes[0].children[0].faces;
    faces.push_back(faces[0]);
    faces[1].priority = 1;
    for (auto& index : faces[1].vertices) index += 3;
    const fs::path path = root / cdb13::relative_path(f);
    fs::create_directories(path.parent_path());
    openflight::write_openflight(path, m);

    ModelLayer layer(root, [](double lat, double lon) {
        return std::optional<double>(100.0 + 3.0 * std::sin(lat * 9e3) * std::cos(lon * 7e3));
    });
    ModelView view;
    view.geospecific = view.geotypical = false;
    view.far_distance = 5000;
    const Camera cam = camera_near(0.0, 600.0);
    settle(layer, cam, view);
    const auto& list = layer.update(cam, view);
    ASSERT_EQ(list.size(), 1u) << layer.stats().last_error;
    const ModelMesh& mesh = *list[0].mesh;
    ASSERT_EQ(mesh.batches.size(), 2u);
    std::vector<Geodetic> at;
    double low = 1e9, high = -1e9;
    for (std::size_t v = 0; v + 2 < mesh.positions.size(); v += 3) {
        at.push_back(ecef_to_geodetic(list[0].position + Vec3d{mesh.positions[v], mesh.positions[v + 1], mesh.positions[v + 2]}));
        low = std::min(low, at.back().height), high = std::max(high, at.back().height);
    }
    EXPECT_GT(high - low, 3.0);  // the ground is uneven
    int checked = 0;
    for (std::uint32_t i = 0; i < mesh.batches[1].count; ++i) {
        const Geodetic& p = at[mesh.indices[mesh.batches[1].first + i]];
        for (std::uint32_t k = 0; k < mesh.batches[0].count; k += 3) {
            const std::uint32_t* t = &mesh.indices[mesh.batches[0].first + k];
            const Geodetic &a = at[t[0]], &b = at[t[1]], &c = at[t[2]];
            const double det = (b.lon - a.lon) * (c.lat - a.lat) - (c.lon - a.lon) * (b.lat - a.lat);
            const double u = ((p.lon - a.lon) * (c.lat - a.lat) - (c.lon - a.lon) * (p.lat - a.lat)) / det;
            const double w = ((b.lon - a.lon) * (p.lat - a.lat) - (p.lon - a.lon) * (b.lat - a.lat)) / det;
            if (!(u >= 0 && w >= 0 && u + w <= 1)) continue;
            EXPECT_NEAR(p.height, a.height + u * (b.height - a.height) + w * (c.height - a.height), 0.005);
            ++checked;
            break;
        }
    }
    EXPECT_GT(checked, int(mesh.batches[1].count) * 9 / 10);
}

// A store with `n` plain all-round lights (type 267) on a line east of
// (kLat, kLon), `spacing_m` apart, all in one tile.
fs::path make_light_store(const std::string& name, int n, double spacing_m) {
    const fs::path root = fs::temp_directory_path() / ("ogccdb_models_" + name);
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);
    cdb13::VectorTile t;
    t.tile = *cdb13::tile_from_latlon(kLat, kLon, 3);
    t.component = {cdb13::kGSFeature, 4, cdb13::FeatureKind::point};
    t.has_z = true;
    t.fields = {attr("CNAM"), attr("AO1")};
    t.class_fields = {attr("CNAM"), attr("FACC"), attr("FSC"), attr("LTYP")};
    t.classes = {{std::string("D"), std::string("GB010"), std::int64_t{0}, std::int64_t{267}}};
    const double deg_per_m = 1.0 / (111320.0 * std::cos(kLat * kDegToRad));
    for (int i = 0; i < n; ++i) {
        cdb13::VectorFeature f;
        f.points = {{kLon + i * spacing_m * deg_per_m, kLat, 10.0}};
        f.values = {std::string("D"), cdb13::FieldValue{}};
        t.features.push_back(f);
    }
    store.write_vector(t);
    return root;
}

Camera high_camera(double height, double east_m = 0.0) {
    Camera c = camera_near(east_m, height);
    c.far_plane = 1.0e7;
    return c;
}

}  // namespace

// The range is along the ground: a camera 100 km straight above a light, which
// is 100 km away in a straight line, still sees it inside a 20 km range.
TEST(Models, LightsStayVisibleFromHighUp) {
    const fs::path root = make_light_store("lights_high", 1, 0.0);
    ModelLayer layer(root, [](double, double) { return std::optional<double>(0.0); });
    ModelView view;
    view.light_distance = 20000.0;
    for (const double height : {1000.0, 100000.0, 1.0e6}) {
        const Camera cam = high_camera(height);
        settle(layer, cam, view);
        layer.update(cam, view);
        EXPECT_EQ(layer.lights().size(), 1u) << "height " << height << ": " << layer.stats().last_error;
    }
    // 30 km to the side (ground distance), from the same height: out of range.
    const Camera aside = high_camera(100000.0, 30000.0);
    settle(layer, aside, view);
    layer.update(aside, view);
    EXPECT_TRUE(layer.lights().empty());
    fs::remove_all(root);
}

// A light fades out over the last fifth of the range and is dropped beyond it.
TEST(Models, LightsFadeAtTheRangeEdge) {
    const fs::path root = make_light_store("lights_fade", 4, 45.0);  // 0, 45, 90, 135 m east
    ModelLayer layer(root, [](double, double) { return std::optional<double>(0.0); });
    ModelView view;
    view.light_distance = 100.0;
    view.light_merge_pixels = 0.0;
    const Camera cam = high_camera(300.0);  // 300 m up, the range is 100 m along the ground
    settle(layer, cam, view);
    layer.update(cam, view);
    const auto& lights = layer.lights();
    ASSERT_EQ(lights.size(), 3u);  // the one at 135 m is out
    float faded = 1.0f;
    for (const LightInstance& l : lights) faded = std::min(faded, l.fade);
    EXPECT_NEAR(faded, 0.5f, 0.05f);  // the light at 90 m is halfway through the last 20 m
    fs::remove_all(root);
}

// Lights that overlap on screen become one light that counts them.
TEST(Models, LightsOverlappingOnScreenMerge) {
    const fs::path root = make_light_store("lights_merge", 200, 0.5);  // 100 m of lights, 0.5 m apart
    ModelLayer layer(root, [](double, double) { return std::optional<double>(0.0); });
    ModelView view;
    const Camera far_cam = high_camera(100000.0);
    settle(layer, far_cam, view);
    layer.update(far_cam, view);
    EXPECT_EQ(layer.stats().lights_in_range, 200u);
    // 100 m seen from 100 km is little over a pixel: one or two cells (it may straddle an edge).
    ASSERT_LE(layer.lights().size(), 2u);
    float merged_total = 0.0f;
    for (const LightInstance& l : layer.lights()) merged_total += l.weight;
    EXPECT_FLOAT_EQ(merged_total, 200.0f);
    // Close up they are apart on screen and stay as they are.
    const Camera near_cam = high_camera(30.0);
    settle(layer, near_cam, view);
    layer.update(near_cam, view);
    EXPECT_GT(layer.lights().size(), 10u);
    EXPECT_EQ(layer.lights().size(), layer.stats().lights_in_range);  // nothing merged
    float total = 0.0f;
    for (const LightInstance& l : layer.lights()) total += l.weight;
    EXPECT_FLOAT_EQ(total, float(layer.stats().lights_in_range));
    fs::remove_all(root);
}

// No more than max_lights are drawn; the merge cell grows to fit them.
TEST(Models, LightsAreCapped) {
    const fs::path root = make_light_store("lights_cap", 400, 1.0);  // 400 m of lights
    ModelLayer layer(root, [](double, double) { return std::optional<double>(0.0); });
    ModelView view;
    view.max_lights = 20;
    const Camera cam = high_camera(1500.0);  // sees about 1.3 km across
    settle(layer, cam, view);
    layer.update(cam, view);
    EXPECT_EQ(layer.stats().lights_in_range, 400u);
    EXPECT_LE(layer.lights().size(), 20u);
    EXPECT_GT(layer.lights().size(), 0u);
    float total = 0.0f;
    for (const LightInstance& l : layer.lights()) total += l.weight;
    EXPECT_FLOAT_EQ(total, 400.0f);  // merged, none lost
    fs::remove_all(root);
}

// A coarse tile holds one light, the fine tile below it holds three (CDB 1.3
// Vol 1 §10.7.1.6.4: the finer tile replaces its parent). From far away the
// default takes the fine tile; without full detail the coarse one stays.
TEST(Models, LightsFullDetailFromFarAway) {
    const fs::path root = fs::temp_directory_path() / "ogccdb_models_lights_detail";
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);
    const double deg_per_m = 1.0 / (111320.0 * std::cos(kLat * kDegToRad));
    for (const int lod : {1, 3}) {
        cdb13::VectorTile t;
        t.tile = *cdb13::tile_from_latlon(kLat, kLon, lod);
        t.component = {cdb13::kGSFeature, 4, cdb13::FeatureKind::point};
        t.has_z = true;
        t.fields = {attr("CNAM"), attr("AO1")};
        t.class_fields = {attr("CNAM"), attr("FACC"), attr("FSC"), attr("LTYP")};
        t.classes = {{std::string("D"), std::string("GB010"), std::int64_t{0}, std::int64_t{267}}};
        for (int i = 0; i < (lod == 1 ? 1 : 3); ++i) {
            cdb13::VectorFeature f;
            f.points = {{kLon + i * 100.0 * deg_per_m, kLat, 10.0}};
            f.values = {std::string("D"), cdb13::FieldValue{}};
            t.features.push_back(f);
        }
        store.write_vector(t);
    }
    ModelLayer layer(root, [](double, double) { return std::optional<double>(0.0); });
    ModelView view;
    view.light_merge_pixels = 0.0;
    const Camera cam = high_camera(300000.0);
    settle(layer, cam, view);
    layer.update(cam, view);
    EXPECT_EQ(layer.lights().size(), 3u) << layer.stats().last_error;
    view.lights_full_detail = false;
    settle(layer, cam, view);
    layer.update(cam, view);
    EXPECT_EQ(layer.lights().size(), 1u);
    fs::remove_all(root);
}

TEST(Models, NetworksLieOnTheTerrainInOrder) {
    const fs::path root = fs::temp_directory_path() / "ogccdb_models_networks";
    fs::remove_all(root);
    cdb13::Store store = cdb13::Store::create(root);
    const auto write = [&](int dataset, int lod) {
        cdb13::VectorTile t;
        t.tile = *cdb13::tile_from_latlon(kLat, kLon, lod);
        t.component = {dataset, 2, cdb13::FeatureKind::lineal};
        t.fields = {attr("CNAM"), attr("WGP")};
        cdb13::VectorFeature f;
        f.lines = {{{kLon, kLat, 0.0}, {kLon + 0.002, kLat, 0.0}}};
        f.values = {std::string(), 6.0};
        t.features = {f};
        store.write_vector(t);
    };
    write(cdb13::kRoadNetwork, 2);
    write(cdb13::kRoadNetwork, 3);  // replaces the coarser one near the camera
    write(cdb13::kHydrographyNetwork, 3);
    write(cdb13::kPowerLineNetwork, 3);

    ModelLayer layer(root, [](double, double) { return std::optional<double>(100.0); });
    EXPECT_TRUE(layer.has_models());
    ModelView view;
    view.networks = true;
    const Camera cam = camera_near(0.0, 600.0);
    settle(layer, cam, view);
    const std::vector<ModelInstance> first = layer.update(cam, view);
    ASSERT_EQ(first.size(), 3u);
    EXPECT_EQ(layer.stats().networks, 3u);
    // Draped ones first, water under the road; the power line is not draped.
    EXPECT_TRUE(first[0].draped && first[1].draped && !first[2].draped);
    EXPECT_LT(first[0].drape_order, first[1].drape_order);
    EXPECT_NE(first[0].id, first[1].id);
    EXPECT_NE(first[0].id, first[2].id);
    const std::vector<ModelInstance>& again = layer.update(cam, view);
    for (std::size_t i = 0; i < first.size(); ++i) EXPECT_EQ(again[i].id, first[i].id);

    view.networks = false;
    EXPECT_TRUE(layer.update(cam, view).empty());
}

TEST(Models, InstancesKeepTheirId) {
    ModelLayer layer(make_store("ids"), [](double, double) { return std::optional<double>(0.0); });
    ModelView view;
    settle(layer, camera_near(0.0), view);
    const std::vector<ModelInstance> a = layer.update(camera_near(0.0), view);
    ASSERT_EQ(a.size(), 2u);
    EXPECT_NE(a[0].id, a[1].id);
    // Nearer to the other one: the order changes, the ids go with the models.
    settle(layer, camera_near(12.0), view);
    for (const ModelInstance& b : layer.update(camera_near(12.0), view))
        for (const ModelInstance& o : a) EXPECT_EQ(b.id == o.id, length(b.position - o.position) < 1e-6);
}
