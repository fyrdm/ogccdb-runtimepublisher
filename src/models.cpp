#include "ogccdb/runtime/models.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <variant>

#include "ogccdb/cdb13/lights.hpp"
#include "ogccdb/cdb13/lod.hpp"
#include "ogccdb/cdb13/model_archive.hpp"
#include "ogccdb/cdb13/model_path.hpp"
#include "ogccdb/cdb13/model_store.hpp"
#include "ogccdb/cdb13/model_texture.hpp"
#include "ogccdb/cdb13/store.hpp"
#include "ogccdb/cdb13/tile_path.hpp"
#include "ogccdb/cdb13/vector.hpp"
#include "ogccdb/openflight/openflight.hpp"
#include "ogccdb/openflight/rgb_image.hpp"
#include "ogccdb/runtime/geodesy.hpp"
#include "ogccdb/runtime/tile_tree.hpp"
#include "ogccdb/runtime/vector_mesh.hpp"
#include "attributes.hpp"

namespace fs = std::filesystem;

namespace ogccdb::runtime {

namespace {

// ---- loaded things ------------------------------------------------------------

enum State { kIdle = 0, kLoading = 1, kReady = 2, kFailed = 3 };

/// A model to load: its key says where it is.
struct ModelSlot {
    bool geospecific = true;
    // A tile of a surface layer (`tile` names it) instead of a model.
    const struct SurfaceLayer* surface = nullptr;
    Vec3d anchor;             // surfaces: where the mesh's origin is (ECEF)
    cdb13::ModelId id;
    cdb13::TileAddress tile;  // archive tile of a geospecific model
    std::atomic<int> state{kIdle};
    std::shared_ptr<const ModelMesh> mesh;  // std::atomic_load/store; set before state becomes kReady
    std::atomic<std::uint64_t> last_used{0};
    float size = 10.0f;               // radius estimate (metres) of the first point that named it
    std::atomic<int> detail{0};       // pixel bucket the mesh is (being) built for
    std::atomic<bool> upgrading{false};
};

/// Tiles laid on the terrain, one mesh each: tiled 2D models, or one component
/// of a network dataset.
struct SurfaceLayer {
    std::optional<cdb13::VectorComponent> network;  // none: tiled 2D models (dataset 310)
    int drape_order = 3;
    TileSet tiles, tree;  // tiles with a file, and their ancestors
    std::unordered_map<cdb13::TileAddress, std::shared_ptr<ModelSlot>, TileAddressHash> slots;  // main thread
};

struct Point {
    std::uint64_t id = 0;  // ModelInstance::id
    double lat = 0, lon = 0;
    Vec3d position;
    std::array<float, 9> axes{};
    float scale = 1.0f;
    float size = 10.0f;  // bounding radius estimate in metres, scale included
    std::shared_ptr<ModelSlot> model;
};

// Pixel bucket of a model `pixels` wide on screen: a power of two, 16 to 2048.
int detail_bucket(double pixels) {
    int b = 16;
    while (b < 2048 && b < pixels) b *= 2;
    return b;
}

/// Mean earth radius, for distances along the ground.
constexpr double kEarthRadius = 6371008.8;

/// Distance along the ground between the points under `a` and `b` (ECEF):
/// the great circle on a sphere, 0.3% off the ellipsoid, which is enough to
/// decide what is in range. Heights do not count.
double ground_distance(Vec3d a, Vec3d b) {
    const double chord = length(normalize(a) - normalize(b));
    return 2.0 * kEarthRadius * std::asin(std::min(chord / 2.0, 1.0));
}

struct LightPoint {
    double lat = 0, lon = 0;
    LightInstance light;  // all but the distance
};

struct PointTile {
    std::atomic<int> state{kIdle};
    std::vector<Point> points;
    std::vector<LightPoint> lights;
};

struct ComponentIndex {
    cdb13::VectorComponent component;
    TileSet tiles;  // tiles that hold a point file
    TileSet tree;   // those and their ancestors
    bool geotypical_default = false;
    bool lights = false;  // a light point component: points are lights, not models
};

struct TileKey {
    std::size_t component;
    cdb13::TileAddress tile;
    bool operator==(const TileKey& o) const { return component == o.component && tile == o.tile; }
};
struct TileKeyHash {
    std::size_t operator()(const TileKey& k) const { return TileAddressHash{}(k.tile) * 31u + k.component; }
};

struct Job {
    double priority = 0;
    std::function<void()> run;
};

// Halves an image (2 x 2 average) until no side is over `max_size`.
std::shared_ptr<const MeshTexture> fit(openflight::RgbImage img, int max_size) {
    while ((img.width > max_size || img.height > max_size) && img.width > 1 && img.height > 1) {
        openflight::RgbImage half;
        half.width = img.width / 2;
        half.height = img.height / 2;
        half.channels = img.channels;
        half.rgba.resize(std::size_t(half.width) * std::size_t(half.height) * 4);
        for (int y = 0; y < half.height; ++y)
            for (int x = 0; x < half.width; ++x)
                for (int k = 0; k < 4; ++k) {
                    auto at = [&](int xx, int yy) {
                        return int(img.rgba[(std::size_t(yy) * std::size_t(img.width) + std::size_t(xx)) * 4 + std::size_t(k)]);
                    };
                    const int sum = at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1);
                    half.rgba[(std::size_t(y) * std::size_t(half.width) + std::size_t(x)) * 4 + std::size_t(k)] =
                        std::uint8_t((sum + 2) / 4);
                }
        img = std::move(half);
    }
    return std::make_shared<const MeshTexture>(std::move(img));
}

/// Cuts the triangles of a mesh along the lines of a grid of `dx` by `dy` cells
/// (units of its x and y) and along one diagonal of every cell, so that each
/// piece lies in one half of one cell. Returns every vertex's place in cells.
/// Triangles that share an edge stay joined.
std::vector<std::array<double, 2>> cut_to_grid(ModelMesh& mesh, double dx, double dy) {
    constexpr double eps = 1e-6;  // cells; closer than this to a line is on it
    std::vector<std::array<double, 2>> at(mesh.positions.size() / 3);
    for (std::size_t v = 0; v < at.size(); ++v) at[v] = {mesh.positions[v * 3] / dx, mesh.positions[v * 3 + 1] / dy};

    for (int family = 0; family < 3; ++family) {  // lines of x, of y, of x + y
        const auto value = [&](std::uint32_t v) {
            return family == 0 ? at[v][0] : family == 1 ? at[v][1] : at[v][0] + at[v][1];
        };
        // Lines are taken in rising order, so an edge is cut the same way in both its triangles.
        std::unordered_map<std::uint64_t, std::uint32_t> cuts;  // edge -> vertex on it
        const auto cut = [&](std::uint32_t a, std::uint32_t b, double line) {
            if (a > b) std::swap(a, b);
            const auto [it, added] = cuts.emplace((std::uint64_t(a) << 32) | b, std::uint32_t(at.size()));
            if (added) {
                const double t = (line - value(a)) / (value(b) - value(a));
                std::array<double, 2> p{at[a][0] + t * (at[b][0] - at[a][0]), at[a][1] + t * (at[b][1] - at[a][1])};
                if (family < 2) p[std::size_t(family)] = line;
                else p[1] = line - p[0];
                at.push_back(p);
                const auto mix = [a = a, b = b, t](auto& v, std::size_t n) {
                    using T = std::decay_t<decltype(v[0])>;
                    for (std::size_t k = 0; k < n; ++k) {
                        const double x = v[a * n + k] + t * (double(v[b * n + k]) - v[a * n + k]);
                        v.push_back(T(std::is_integral_v<T> ? std::round(x) : x));
                    }
                };
                mix(mesh.positions, 3), mix(mesh.normals, 3), mix(mesh.colors, 4), mix(mesh.uvs, 2);
            }
            return it->second;
        };
        std::vector<std::uint32_t> indices;
        for (MeshBatch& batch : mesh.batches) {
            const auto first = std::uint32_t(indices.size());
            for (std::uint32_t i = 0; i + 2 < batch.count; i += 3) {
                const std::uint32_t* t = &mesh.indices[batch.first + i];
                std::vector<std::array<std::uint32_t, 3>> todo{{t[0], t[1], t[2]}};
                while (!todo.empty()) {
                    auto [a, b, c] = todo.back();
                    todo.pop_back();
                    const double line = std::floor(std::min({value(a), value(b), value(c)}) + eps) + 1;
                    if (!(std::max({value(a), value(b), value(c)}) > line + eps)) {
                        indices.insert(indices.end(), {a, b, c});
                        continue;
                    }
                    const auto side = [&](std::uint32_t v) {
                        return value(v) < line - eps ? -1 : value(v) > line + eps ? 1 : 0;
                    };
                    const auto put = [&](int s, std::uint32_t u, std::uint32_t v, std::uint32_t w) {
                        if (s < 0) indices.insert(indices.end(), {u, v, w});
                        else todo.push_back({u, v, w});
                    };
                    // Turn the triangle until `a` is alone on its side, or on the line.
                    while (side(a) == side(b) || side(a) == side(c) || (side(b) == 0 || side(c) == 0))
                        std::tie(a, b, c) = std::make_tuple(b, c, a);
                    if (side(a) == 0) {
                        const std::uint32_t m = cut(b, c, line);
                        put(side(b), a, b, m);
                        put(side(c), a, m, c);
                    } else {
                        const std::uint32_t m = cut(a, b, line), n = cut(c, a, line);
                        put(side(a), a, m, n);
                        put(side(b), m, b, c);
                        put(side(b), m, c, n);
                    }
                }
            }
            batch.first = first;
            batch.count = std::uint32_t(indices.size()) - first;
        }
        mesh.indices = std::move(indices);
    }
    return at;
}

/// Merges lights that fall within one `cell` (pixels) of the screen into one,
/// at their mean position, with `weight` their count. Only plain lights merge:
/// steady, all-round, same colour and kind (runway or area); flashing,
/// directional and slope lights keep their own look and pass through.
struct MergeScratch {  // kept between frames: allocating these afresh every frame costs more than the merge
    std::vector<std::pair<std::uint64_t, std::uint32_t>> table;
    std::vector<Vec3d> position_sum;  // weighted sums, by index in the output
    std::vector<double> intensity_sum;
};

void merge_lights(const std::vector<LightInstance>& in, const Mat4d& view_projection, int width, int height,
                  double cell, MergeScratch& scratch, std::vector<LightInstance>& out) {
    out.clear();
    out.reserve(in.size());
    // Open-addressing table of cell key -> index in `out` (a plain unordered_map
    // is several times slower at 100 000 lights a frame). Key 0 means empty.
    std::size_t size = 16;
    int shift = 60;
    while (size < 2 * in.size()) size *= 2, --shift;
    auto& table = scratch.table;
    table.assign(size, {0, 0});
    auto& position_sum = scratch.position_sum;
    auto& intensity_sum = scratch.intensity_sum;
    position_sum.clear();
    intensity_sum.clear();
    position_sum.reserve(in.size());
    intensity_sum.reserve(in.size());
    for (const LightInstance& l : in) {
        const bool plain = l.flash_period <= 0.0f && l.slope_angle <= 0.0f && l.direction[0] == 0.0f &&
                           l.direction[1] == 0.0f && l.direction[2] == 0.0f;
        const Vec4d c = view_projection * Vec4d{l.position.x, l.position.y, l.position.z, 1.0};
        if (!plain || c.w <= 0.0) {
            out.push_back(l);
            position_sum.push_back({});
            intensity_sum.push_back(0.0);
            continue;
        }
        const double x = (c.x / c.w * 0.5 + 0.5) * width, y = (c.y / c.w * 0.5 + 0.5) * height;
        // Cell numbers are clamped: a light far off screen still merges with its neighbours.
        const auto cx = std::uint64_t(std::clamp(x / cell, -1000.0, 60000.0) + 1000.0);
        const auto cy = std::uint64_t(std::clamp(y / cell, -1000.0, 60000.0) + 1000.0);
        const std::uint64_t rgb = (std::uint64_t(l.color[0]) << 16) | (std::uint64_t(l.color[1]) << 8) | l.color[2];
        // Bit 62 keeps the key non-zero, bit 63 the dim area lights apart from
        // runway-type lights of the same colour.
        const std::uint64_t key =
            (cx << 40) | (cy << 24) | rgb | (std::uint64_t(1) << 62) | (l.intensity < 0.99f ? (std::uint64_t(1) << 63) : 0);
        std::size_t slot = std::size_t((key * 0x9E3779B97F4A7C15ull) >> shift);  // the high bits of the product mix all of the key
        while (table[slot].first != 0 && table[slot].first != key) slot = (slot + 1) & (size - 1);
        if (table[slot].first == 0) {
            table[slot] = {key, std::uint32_t(out.size())};
            out.push_back(l);
            position_sum.push_back(l.position * double(l.weight));
            intensity_sum.push_back(double(l.intensity) * l.weight);
        } else {
            const std::uint32_t i = table[slot].second;
            LightInstance& dst = out[i];
            position_sum[i] += l.position * double(l.weight);
            intensity_sum[i] += double(l.intensity) * l.weight;
            dst.weight += l.weight;
            dst.position = position_sum[i] / double(dst.weight);
            dst.intensity = float(intensity_sum[i] / dst.weight);
            dst.fade = std::max(dst.fade, l.fade);
            dst.distance = std::min(dst.distance, l.distance);
        }
    }
}

}  // namespace

struct ModelLayer::Impl {
    fs::path root;
    std::optional<cdb13::Store> store;
    GroundHeight ground;
    ModelLayerOptions options;
    std::vector<ComponentIndex> components;
    cdb13::LightTypes light_types;
    std::unordered_map<int, cdb13::LightLook> looks;  // by LTYP, filled on first use (under `m`)
    std::vector<std::unique_ptr<SurfaceLayer>> surfaces;

    // Shared with the workers, under `m`.
    mutable std::mutex m;
    mutable std::condition_variable work_cv, idle_cv;
    std::vector<Job> jobs;  // a heap: the highest priority on top
    std::size_t running = 0;
    bool stop = false;
    std::size_t failed_total = 0;
    std::string last_error;
    std::unordered_map<std::string, std::shared_ptr<ModelSlot>> slots;
    // Decoded textures, kept while a mesh holds them (file + "|" + member).
    std::unordered_map<std::string, std::weak_ptr<const MeshTexture>> textures;

    // Main thread only.
    std::unordered_map<TileKey, std::shared_ptr<PointTile>, TileKeyHash> point_tiles;
    std::vector<ModelInstance> instances;
    std::vector<LightInstance> light_list;
    std::vector<LightInstance> merged_lights;  // scratch for the merge
    MergeScratch merge_scratch;
    std::uint64_t frame = 0;
    ModelStats last_stats;
    std::vector<std::thread> workers;

    // ---- slots ----
    std::shared_ptr<ModelSlot> slot_for(const std::string& key, const std::function<void(ModelSlot&)>& init) {
        std::lock_guard<std::mutex> lock(m);
        auto& s = slots[key];
        if (!s) {
            s = std::make_shared<ModelSlot>();
            init(*s);
        }
        return s;
    }

    void fail(const std::string& what) {
        std::lock_guard<std::mutex> lock(m);
        ++failed_total;
        last_error = what;
    }

    // ---- jobs ----
    static bool by_priority(const Job& a, const Job& b) { return a.priority < b.priority; }

    void enqueue(double priority, std::function<void()> run) {
        {
            std::lock_guard<std::mutex> lock(m);
            jobs.push_back({priority, std::move(run)});
            std::push_heap(jobs.begin(), jobs.end(), by_priority);
        }
        work_cv.notify_one();
    }

    void worker_loop() {
        std::unique_lock<std::mutex> lock(m);
        for (;;) {
            work_cv.wait(lock, [&] { return stop || !jobs.empty(); });
            if (stop) return;
            std::pop_heap(jobs.begin(), jobs.end(), by_priority);
            Job job = std::move(jobs.back());
            jobs.pop_back();
            ++running;
            lock.unlock();
            job.run();
            lock.lock();
            --running;
            if (jobs.empty() && running == 0) idle_cv.notify_all();
        }
    }

    // ---- loading ----
    /// Loads the texture a palette path names, relative to `model_dir`, once
    /// for all the models that use it (CDB 1.3 Vol 6 §6.13.4).
    std::shared_ptr<const MeshTexture> texture(const fs::path& model_dir, const std::string& path, int max_size) {
        const auto where = cdb13::locate_model_texture(root, model_dir, path);
        if (!where) return nullptr;
        const std::string key = where->file.string() + "|" + where->member + "|" + std::to_string(max_size);
        {
            std::lock_guard<std::mutex> lock(m);
            if (auto hit = textures[key].lock()) return hit;
        }
        try {
            auto img = fit(openflight::decode_rgb_image(cdb13::read_model_texture(*where), key), max_size);
            std::lock_guard<std::mutex> lock(m);
            auto& cached = textures[key];
            if (auto other = cached.lock()) return other;  // another worker was faster
            cached = img;
            return img;
        } catch (const std::exception&) {
            return nullptr;
        }
    }

    void load_model(const std::shared_ptr<ModelSlot>& s) {
        try {
            openflight::Model model;
            ExternalLoader external;
            fs::path model_dir;
            if (s->surface) {
                if (s->surface->network) load_network(s);
                else load_tiled_2d(s);
                return;
            }
            if (s->geospecific) {
                // CDB 1.3 Vol 1 §10.8.1: the geometry archive of the tile at the model's LOD.
                cdb13::TileFile f;
                f.tile = s->tile;
                f.dataset = cdb13::kGSModelGeometry;
                f.extension = "zip";
                const fs::path archive = root / cdb13::relative_path(f);
                model_dir = archive.parent_path();
                f.extension = "flt";
                const std::string member = cdb13::gsmodel_file_name(f, s->id);
                model = openflight::read_openflight(cdb13::read_model_archive_member(archive, member), member);
            } else {
                const auto path = cdb13::find_gtmodel(root, s->id);
                if (!path) throw std::runtime_error("model " + s->id.modl + " is not in the GTModel library");
                model = openflight::read_openflight(*path);
                const fs::path dir = path->parent_path();
                model_dir = dir;
                external = [dir](const std::string& p) -> std::optional<openflight::Model> {
                    try {
                        return openflight::read_openflight(dir / p);
                    } catch (const std::exception&) {
                        return std::nullopt;
                    }
                };
            }
            // Detail for the size the model has on screen: textures no larger than
            // its pixel bucket, and the coarsest model LOD whose dropped details
            // stay under about 2 pixels.
            const int detail = std::max(16, s->detail.load());
            const int tex_size = std::min(detail, options.max_texture_size);
            const double metres_per_pixel = 2.0 * double(s->size) / double(detail);
            const TextureLoader textures = [this, model_dir, tex_size](const std::string& p) {
                return texture(model_dir, p, tex_size);
            };
            // Under 64 pixels a model's textures are baked into its colours: one
            // draw instead of one per texture.
            auto mesh = std::make_shared<const ModelMesh>(
                build_model_mesh(model, external, textures, 2.0 * metres_per_pixel, detail < 64));
            std::lock_guard<std::mutex> lock(m);
            std::atomic_store(&s->mesh, std::shared_ptr<const ModelMesh>(std::move(mesh)));
            s->state.store(kReady, std::memory_order_release);
            s->upgrading.store(false);
        } catch (const std::exception& e) {
            {
                std::lock_guard<std::mutex> lock(m);
                if (!std::atomic_load(&s->mesh)) s->state.store(kFailed, std::memory_order_release);
                s->upgrading.store(false);
            }
            fail(e.what());
        }
    }

    /// How closely a surface follows the terrain, metres: about the post spacing
    /// of its tile's LOD (1024 posts a side from LOD 0 on, Vol 1 §7.1.2), but no
    /// closer than `least`.
    static double surface_spacing(const cdb13::GeoExtent& e, double least) {
        return std::max(least, (e.north - e.south) * 110574.0 / 1024.0);
    }

    /// A tiled 2D model (runways, taxiways, aprons): one OpenFlight file per
    /// tile (CDB 1.3 Vol 1 §10.8.3), laid on the terrain.
    void load_tiled_2d(const std::shared_ptr<ModelSlot>& s) {
        cdb13::TileFile f;
        f.tile = s->tile;
        f.dataset = cdb13::kT2DModelGeometry;
        f.extension = "flt";
        const fs::path path = root / cdb13::relative_path(f);
        const openflight::Model model = openflight::read_openflight(path);
        const fs::path dir = path.parent_path();
        const int tex_size = std::min(512, options.max_texture_size);
        const TextureLoader textures = [this, dir, tex_size](const std::string& p) { return texture(dir, p, tex_size); };
        // Markings lie on the same plane as the pavement under them and are
        // drawn after it, so the face order is kept.
        ModelMesh mesh = build_model_mesh(model, {}, textures, 0.0, false, true);

        // Vertex X and Y are degrees: longitude and latitude, or (as some stores
        // write them with a flat-earth header) offsets from the tile's south-west
        // corner. Z is the height above the terrain (see docs/DECISIONS.md).
        const cdb13::GeoExtent e = cdb13::extent(s->tile);
        const double w = e.east - e.west, hgt = e.north - e.south;
        bool offsets = true;
        for (std::size_t i = 0; i + 2 < mesh.positions.size(); i += 3) {
            const double x = mesh.positions[i], y = mesh.positions[i + 1];
            if (x < -0.01 * w || x > 1.01 * w || y < -0.01 * hgt || y > 1.01 * hgt) offsets = false;
        }
        const double clat = (e.south + e.north) / 2, clon = (e.west + e.east) / 2;
        const auto ground_at = [&](double lat, double lon) {
            const auto g = ground ? ground(lat, lon) : std::nullopt;
            return g.value_or(0.0);
        };
        s->anchor = geodetic_to_ecef({clat, clon, ground_at(clat, clon)});
        // A runway can be two triangles: cut them to follow the terrain. All faces
        // are cut along one grid and take their height from its points, so
        // markings stay on the pavement whatever the terrain does under them.
        const double cell = surface_spacing(e, 30.0) / std::sqrt(2.0);
        const double dx = cell / (111320.0 * std::cos(clat * kDegToRad)), dy = cell / 110574.0;
        const std::vector<std::array<double, 2>> at = cut_to_grid(mesh, dx, dy);
        const auto place = [&](double i, double j) {
            return std::make_pair((offsets ? e.south : 0.0) + j * dy, (offsets ? e.west : 0.0) + i * dx);
        };
        std::map<std::pair<double, double>, std::optional<double>> grid;
        const auto grid_height = [&](double i, double j) {
            const auto [it, added] = grid.try_emplace({i, j});
            if (added && ground) {
                const auto [lat, lon] = place(i, j);
                it->second = ground(lat, lon);
            }
            return it->second;
        };
        const auto surface_height = [&](double x, double y) {
            const double i = std::floor(x), j = std::floor(y);
            double u = x - i, v = y - j;
            const bool upper = u + v > 1.0;
            const auto o = grid_height(i + upper, j + upper);
            const auto p = grid_height(i + !upper, j + upper), q = grid_height(i + upper, j + !upper);
            if (upper) u = 1.0 - u, v = 1.0 - v;
            // p is the neighbour along x, q along y.
            if (o && p && q) return *o + u * (*p - *o) + v * (*q - *o);
            const auto [lat, lon] = place(x, y);  // at the edge of the terrain
            return ground_at(lat, lon);
        };
        float radius = 0;
        for (std::size_t i = 0; i + 2 < mesh.positions.size(); i += 3) {
            const auto [x, y] = at[i / 3];
            const auto [lat, lon] = place(x, y);
            const Vec3d p = geodetic_to_ecef({lat, lon, surface_height(x, y) + mesh.positions[i + 2]}) - s->anchor;
            const Vec3d up = ellipsoid_up(lat, lon);
            mesh.positions[i] = float(p.x), mesh.positions[i + 1] = float(p.y), mesh.positions[i + 2] = float(p.z);
            mesh.normals[i] = float(up.x), mesh.normals[i + 1] = float(up.y), mesh.normals[i + 2] = float(up.z);
            radius = std::max(radius, float(length(p)));
        }
        mesh.radius = radius;
        publish(s, std::move(mesh));
    }

    void publish(const std::shared_ptr<ModelSlot>& s, ModelMesh mesh) {
        auto ready = std::make_shared<const ModelMesh>(std::move(mesh));
        std::lock_guard<std::mutex> lock(m);
        std::atomic_store(&s->mesh, std::shared_ptr<const ModelMesh>(std::move(ready)));
        s->state.store(kReady, std::memory_order_release);
    }

    /// One tile of a road, rail, power line or water network, laid on the terrain.
    void load_network(const std::shared_ptr<ModelSlot>& s) {
        const auto t = store->read_vector(s->tile, *s->surface->network);
        if (!t) throw std::runtime_error("a network tile is gone");
        VectorMesh v = build_vector_mesh(*t, ground, surface_spacing(cdb13::extent(s->tile), 10.0));
        s->anchor = v.anchor;
        publish(s, std::move(v.mesh));
    }

    /// Tiles of a surface layer to draw: the finest existing tile near the camera
    /// (a finer tile replaces its coarser parent), coarser ones further away.
    static void select_surface(const SurfaceLayer& layer, const cdb13::TileAddress& tile,
                               std::optional<cdb13::TileAddress> fallback, const Camera& cam, double far_distance,
                               std::vector<cdb13::TileAddress>& out) {
        const cdb13::GeoExtent e = cdb13::extent(tile);
        const double mid_lat = (e.south + e.north) / 2;
        const double width = (e.east - e.west) * std::cos(mid_lat * kDegToRad) * 111320.0;
        const double height = (e.north - e.south) * 110574.0;
        const double radius = 0.5 * std::hypot(width, height) + 1000.0;
        const double d_centre = length(centre_of(e) - cam.position);
        if (d_centre - radius > far_distance) return;
        if (layer.tiles.count(tile)) fallback = tile;
        bool refine = false;
        if (d_centre < 3.0 * std::max(width, height))
            for (const cdb13::TileAddress& k : child_tiles(tile))
                if (layer.tree.count(k)) refine = true;
        if (refine) {
            // A finer tile replaces its coarser parent, as for vector tiles (CDB
            // 1.3 Vol 1 §10.7.1.6.4; the spec says nothing for tiled 2D models).
            for (const cdb13::TileAddress& k : child_tiles(tile))
                if (layer.tree.count(k)) select_surface(layer, k, std::nullopt, cam, far_distance, out);
        } else if (fallback) {
            out.push_back(*fallback);
        }
    }

    void load_points(std::size_t ci, const cdb13::TileAddress& tile, const std::shared_ptr<PointTile>& out) {
        try {
            const ComponentIndex& c = components[ci];
            const auto t = store->read_vector(tile, c.component);
            if (t && !t->features.empty()) {
                const Attributes a(*t);
                if (c.lights) {
                    out->lights.reserve(t->features.size());
                    for (std::size_t i = 0; i < t->features.size(); ++i) add_light(*t, a, i, out->lights);
                } else if (a.has("MODL")) {
                    out->points.reserve(t->features.size());
                    for (std::size_t i = 0; i < t->features.size(); ++i) add_point(*t, a, i, c, out->points);
                }
            }
            out->state.store(kReady, std::memory_order_release);
        } catch (const std::exception& e) {
            out->state.store(kFailed, std::memory_order_release);
            fail(e.what());
        }
    }

    cdb13::LightLook look_of(int ltyp) {
        std::lock_guard<std::mutex> lock(m);
        const auto it = looks.find(ltyp);
        if (it != looks.end()) return it->second;
        return looks[ltyp] = cdb13::light_look(light_types, ltyp);
    }

    void add_light(const cdb13::VectorTile& t, const Attributes& a, std::size_t i, std::vector<LightPoint>& out) {
        const cdb13::VectorFeature& f = t.features[i];
        if (f.points.empty()) return;
        const cdb13::Position& pos = f.points.front();
        const cdb13::LightLook look = look_of(int(a.number(i, "LTYP").value_or(0)));
        LightPoint lp;
        lp.lat = pos.lat;
        lp.lon = pos.lon;
        // Requirement 110: with AHGT the Z is absolute, else above the terrain;
        // without Z the light sits on the terrain (Requirement 109 text).
        const bool absolute = t.has_z && a.get(i, "AHGT") && as_bool(*a.get(i, "AHGT"));
        double h = t.has_z && std::abs(pos.z) < 10000.0 ? pos.z : 0.0;
        if (!absolute) h += (ground ? ground(pos.lat, pos.lon) : std::nullopt).value_or(0.0);
        LightInstance& l = lp.light;
        l.position = geodetic_to_ecef({pos.lat, pos.lon, h});
        const Vec3d up = ellipsoid_up(pos.lat, pos.lon);
        l.up = {float(up.x), float(up.y), float(up.z)};
        // Directional lights shine towards AO1, degrees clockwise from north
        // (Requirement 109); without AO1 they shine all round.
        if (look.directional && a.get(i, "AO1") && a.number(i, "AO1")) {
            const double ao1 = *a.number(i, "AO1") * kDegToRad;
            const Vec3d dir = local_north(pos.lat, pos.lon) * std::cos(ao1) + local_east(pos.lat, pos.lon) * std::sin(ao1);
            l.direction = {float(dir.x), float(dir.y), float(dir.z)};
        }
        l.color = look.color;
        l.intensity = look.intensity;
        l.flash_period = look.flash_period;
        l.slope_angle = look.slope_angle;
        // LPH: the light's phase, read as milliseconds into its cycle (see docs/DECISIONS.md).
        l.phase = float(a.number(i, "LPH").value_or(0.0) / 1000.0);
        out.push_back(lp);
    }

    void add_point(const cdb13::VectorTile& t, const Attributes& a, std::size_t i, const ComponentIndex& c,
                   std::vector<Point>& out) {
        const cdb13::VectorFeature& f = t.features[i];
        if (f.points.empty()) return;
        const std::string modl = a.text(i, "MODL");
        if (modl.empty()) return;
        cdb13::ModelId id;
        id.feature_code = a.text(i, "FACC");
        id.fsc = int(a.number(i, "FSC").value_or(0));
        id.modl = modl;
        if (!cdb13::is_valid_feature_code(id.feature_code) || !cdb13::is_valid_model_name(modl)) return;
        // MODT (CDB 1.3 Vol 1 §10.7.1.1.1): "T" geotypical, "S" geospecific; without it the
        // dataset says: GSFeature points have geospecific models, GTFeature ones geotypical.
        const std::string modt = a.text(i, "MODT");
        const bool geospecific = modt.empty() ? !c.geotypical_default : (modt[0] != 'T' && modt[0] != 't');

        Point p;
        const cdb13::Position& pos = f.points.front();
        p.lat = pos.lat;
        p.lon = pos.lon;
        // Requirement 108: Z is the height above the terrain unless AHGT says it is absolute.
        const bool absolute = t.has_z && a.get(i, "AHGT") && as_bool(*a.get(i, "AHGT"));
        // Some stores fill Z with 99999 for "no value": treated as 0 (see docs/DECISIONS.md).
        double h = t.has_z && std::abs(pos.z) < 10000.0 ? pos.z : 0.0;
        if (!absolute) {
            const auto g = ground ? ground(pos.lat, pos.lon) : std::nullopt;
            h += g.value_or(0.0);
        }
        p.position = geodetic_to_ecef({pos.lat, pos.lon, h});
        const double ao1 = a.number(i, "AO1").value_or(0.0) * kDegToRad;
        const Vec3d east = local_east(pos.lat, pos.lon), north = local_north(pos.lat, pos.lon);
        const Vec3d up = ellipsoid_up(pos.lat, pos.lon);
        // The model's Y axis points at AO1 degrees clockwise from north (Requirement 108).
        const Vec3d y = north * std::cos(ao1) + east * std::sin(ao1);
        const Vec3d x = east * std::cos(ao1) - north * std::sin(ao1);
        const double sx = a.number(i, "SCALx").value_or(1.0), sy = a.number(i, "SCALy").value_or(1.0),
                     sz = a.number(i, "SCALz").value_or(1.0);
        p.scale = float(std::max({std::abs(sx), std::abs(sy), std::abs(sz)}));
        // Size before the model is loaded: its bounding sphere radius (BSR), else
        // half its height (HGT), else 10 m (CDB 1.3 Vol 1 §5.7.1.3 attributes).
        const double bsr = a.number(i, "BSR").value_or(0.0), hgt = a.number(i, "HGT").value_or(0.0);
        p.size = float((bsr > 0 ? bsr : hgt > 0 ? hgt / 2 : 10.0) * p.scale);
        const Vec3d cols[3] = {x * sx, y * sy, up * sz};
        for (int k = 0; k < 3; ++k)
            p.axes[std::size_t(k * 3 + 0)] = float(cols[k].x), p.axes[std::size_t(k * 3 + 1)] = float(cols[k].y),
            p.axes[std::size_t(k * 3 + 2)] = float(cols[k].z);

        std::string key;
        if (geospecific) {
            // The archive is the tile at the model's LOD (MLOD); without one, the point's own.
            const int mlod = int(a.number(i, "MLOD").value_or(t.tile.lod));
            const auto at = cdb13::tile_from_latlon(pos.lat, pos.lon, std::min(mlod, cdb13::kMaxLod));
            if (!at) return;
            cdb13::TileFile f2;
            f2.tile = *at;
            f2.dataset = cdb13::kGSModelGeometry;
            f2.extension = "flt";
            key = "S|" + cdb13::gsmodel_file_name(f2, id);
            p.model = slot_for(key, [&](ModelSlot& s) {
                s.geospecific = true;
                s.id = id;
                s.tile = *at;
                s.size = p.size;
            });
        } else {
            key = "T|" + id.feature_code + "|" + std::to_string(id.fsc) + "|" + id.modl;
            p.model = slot_for(key, [&](ModelSlot& s) {
                s.geospecific = false;
                s.id = id;
                s.size = p.size;
            });
        }
        // The same point seen again, also from a coarser or finer tile that copies it, keeps its id.
        std::uint64_t h64 = std::hash<std::string>{}(key);
        for (const double v : {pos.lat, pos.lon, ao1})
            h64 ^= std::hash<double>{}(v) + 0x9e3779b97f4a7c15ull + (h64 << 6) + (h64 >> 2);
        p.id = h64;
        out.push_back(std::move(p));
    }

    // ---- per frame ----
    struct Emission {
        std::size_t component;
        cdb13::TileAddress source;  // tile whose points are drawn
        cdb13::GeoExtent area;      // only the ones inside this area
    };

    static Vec3d centre_of(const cdb13::GeoExtent& e) {
        return geodetic_to_ecef({(e.south + e.north) / 2, (e.west + e.east) / 2, 0.0});
    }

    void select(std::size_t ci, const cdb13::TileAddress& tile, std::optional<cdb13::TileAddress> fallback,
                const Camera& cam, double far_distance, bool full_detail, std::vector<Emission>& out) const {
        const ComponentIndex& c = components[ci];
        const cdb13::GeoExtent e = cdb13::extent(tile);
        const double mid_lat = (e.south + e.north) / 2;
        const double width = (e.east - e.west) * std::cos(mid_lat * kDegToRad) * 111320.0;
        const double height = (e.north - e.south) * 110574.0;
        const double radius = 0.5 * std::hypot(width, height) + 1000.0;
        const double d_centre = length(centre_of(e) - cam.position);
        // How far the tile is for the range test: lights count along the ground
        // (see ModelView::light_distance), models in a straight line.
        const double reach = c.lights ? ground_distance(centre_of(e), cam.position) : d_centre;
        if (reach - radius > far_distance) return;
        if (c.tiles.count(tile)) fallback = tile;
        // Which tile holds the points is a level-of-detail choice and stays on
        // the straight distance: a finer tile only when the camera is near it.
        bool refine = false;
        const bool close_enough = d_centre < 1.5 * std::max(width, height);
        // Lights exist at some levels only: while no coarser tile holds any,
        // go down to the first that does, however far the camera is. With
        // `full_detail` they go down to the finest tile in range regardless.
        if (close_enough || (c.lights && (full_detail || !fallback))) {
            for (const cdb13::TileAddress& k : child_tiles(tile))
                if (c.tree.count(k)) refine = true;
        }
        if (refine) {
            for (const cdb13::TileAddress& k : child_tiles(tile)) select(ci, k, fallback, cam, far_distance, full_detail, out);
        } else if (fallback) {
            out.push_back({ci, *fallback, e});
        }
    }
};

ModelLayer::ModelLayer(const fs::path& cdb_root, GroundHeight ground, ModelLayerOptions options)
    : impl_(new Impl) {
    Impl& d = *impl_;
    d.store.emplace(cdb13::Store::open(cdb_root));
    d.root = d.store->root();
    d.ground = std::move(ground);
    d.options = options;
    // Point features that name models: man-made and tree components of the
    // GSFeature and GTFeature datasets (CDB 1.3 Vol 1 Tables 5-24, 5-25).
    for (const int dataset : {cdb13::kGSFeature, cdb13::kGTFeature}) {
        for (const int selector1 : {1, 2}) {
            const cdb13::VectorComponent comp{dataset, selector1, cdb13::FeatureKind::point};
            if (!cdb13::is_valid(comp)) continue;
            ComponentIndex ci;
            ci.component = comp;
            ci.geotypical_default = dataset == cdb13::kGTFeature;
            for (const cdb13::TileFile& f : d.store->list_tiles({dataset, std::nullopt, std::nullopt})) {
                if (f.extension != "shp" || f.selector1 != selector1 || f.selector2 != cdb13::feature_selector2(comp.kind))
                    continue;
                ci.tiles.insert(f.tile);
                for (std::optional<cdb13::TileAddress> t = f.tile; t; t = cdb13::parent_tile(*t)) {
                    if (!ci.tree.insert(*t).second) break;
                }
            }
            if (!ci.tiles.empty()) d.components.push_back(std::move(ci));
        }
    }
    // Light points: the airport and environmental light components of the
    // GSFeature dataset (CDB 1.3 Vol 1 Table 5-24); they place no models.
    d.light_types = cdb13::LightTypes::for_store(d.root);
    for (const int selector1 : {4, 5}) {
        const cdb13::VectorComponent comp{cdb13::kGSFeature, selector1, cdb13::FeatureKind::point};
        ComponentIndex ci;
        ci.component = comp;
        ci.lights = true;
        for (const cdb13::TileFile& f : d.store->list_tiles({cdb13::kGSFeature, std::nullopt, std::nullopt})) {
            if (f.extension != "shp" || f.selector1 != selector1 || f.selector2 != cdb13::feature_selector2(comp.kind))
                continue;
            ci.tiles.insert(f.tile);
            for (std::optional<cdb13::TileAddress> t = f.tile; t; t = cdb13::parent_tile(*t))
                if (!ci.tree.insert(*t).second) break;
        }
        if (!ci.tiles.empty()) d.components.push_back(std::move(ci));
    }
    // Surfaces laid on the terrain: tiled 2D models, and the networks (CDB 1.3
    // Vol 1 Tables 5-27 to 5-30; the airport network, 201 S003, is left out: it
    // repeats the runways and taxiways of the tiled 2D models).
    const auto add_surface = [&](std::optional<cdb13::VectorComponent> network, int order) {
        auto layer = std::make_unique<SurfaceLayer>();
        layer->network = network;
        layer->drape_order = order;
        const int dataset = network ? network->dataset : cdb13::kT2DModelGeometry;
        for (const cdb13::TileFile& f : d.store->list_tiles({dataset, std::nullopt, std::nullopt})) {
            if (network ? f.extension != "shp" || f.selector1 != network->selector1 ||
                              f.selector2 != cdb13::feature_selector2(network->kind)
                        : f.extension != "flt")
                continue;
            layer->tiles.insert(f.tile);
            for (std::optional<cdb13::TileAddress> t = f.tile; t; t = cdb13::parent_tile(*t))
                if (!layer->tree.insert(*t).second) break;
        }
        if (!layer->tiles.empty()) d.surfaces.push_back(std::move(layer));
    };
    add_surface(std::nullopt, 3);
    add_surface(cdb13::VectorComponent{cdb13::kRoadNetwork, 2, cdb13::FeatureKind::lineal}, 2);
    add_surface(cdb13::VectorComponent{cdb13::kRailRoadNetwork, 2, cdb13::FeatureKind::lineal}, 1);
    add_surface(cdb13::VectorComponent{cdb13::kPowerLineNetwork, 2, cdb13::FeatureKind::lineal}, 0);
    add_surface(cdb13::VectorComponent{cdb13::kHydrographyNetwork, 2, cdb13::FeatureKind::lineal}, 0);
    add_surface(cdb13::VectorComponent{cdb13::kHydrographyNetwork, 2, cdb13::FeatureKind::polygon}, 0);
    const int n = std::max(1, options.worker_threads);
    for (int i = 0; i < n; ++i) d.workers.emplace_back([this] { impl_->worker_loop(); });
}

ModelLayer::~ModelLayer() {
    {
        std::lock_guard<std::mutex> lock(impl_->m);
        impl_->stop = true;
    }
    impl_->work_cv.notify_all();
    for (std::thread& t : impl_->workers) t.join();
}

bool ModelLayer::has_models() const { return !impl_->components.empty() || !impl_->surfaces.empty(); }

const std::vector<ModelInstance>& ModelLayer::update(const Camera& camera, const ModelView& view) {
    Impl& d = *impl_;
    ++d.frame;
    d.instances.clear();
    d.light_list.clear();
    ModelStats& s = d.last_stats;
    const std::size_t meshes = s.meshes, textures = s.textures;  // counted twice a second, below
    s = {};

    std::vector<Impl::Emission> picks;
    for (std::size_t ci = 0; ci < d.components.size(); ++ci) {
        const ComponentIndex& c = d.components[ci];
        if (c.lights ? !view.lights : c.geotypical_default ? !view.geotypical : !view.geospecific) continue;
        const double range = c.lights ? view.light_distance : view.far_distance;
        // The roots of the tile tree: the coarsest tile of each geocell that holds a tile.
        for (const cdb13::TileAddress& t : c.tree)
            if (t.lod == cdb13::kMinLod) d.select(ci, t, std::nullopt, camera, range, view.lights_full_detail, picks);
    }

    const Frustum frustum = Frustum::from_matrix(camera.projection() * camera.view());
    struct Wanted {
        double distance;
        std::shared_ptr<ModelSlot> slot;
        int detail;
    };
    // Pixels per metre at 1 m distance.
    const double pixel_scale = camera.viewport_height / (2.0 * std::tan(camera.fov_y / 2.0));
    std::vector<Wanted> to_load, upgrades;
    std::size_t new_tile_jobs = 0;
    // Light range along the ground, as chords of the unit sphere: for a ground
    // distance g the chord is 2 sin(g / 2R). Lights fade over the last fifth.
    const Vec3d cam_down = normalize(camera.position);
    const double chord_range = 2.0 * std::sin(std::min(view.light_distance / (2.0 * kEarthRadius), 1.5));
    const double chord_fade = 2.0 * std::sin(std::min(0.8 * view.light_distance / (2.0 * kEarthRadius), 1.5));
    for (const Impl::Emission& e : picks) {
        const TileKey key{e.component, e.source};
        auto& pt = d.point_tiles[key];
        if (!pt) pt = std::make_shared<PointTile>();
        if (pt->state.load(std::memory_order_acquire) == kIdle) {
            if (new_tile_jobs >= 8) continue;
            ++new_tile_jobs;
            pt->state.store(kLoading);
            const double pri = -length(Impl::centre_of(cdb13::extent(e.source)) - camera.position);
            const std::shared_ptr<PointTile> keep = pt;
            const std::size_t ci = e.component;
            const cdb13::TileAddress src = e.source;
            d.enqueue(pri, [&d, ci, src, keep] { d.load_points(ci, src, keep); });
            continue;
        }
        if (pt->state.load(std::memory_order_acquire) != kReady) continue;
        ++s.point_tiles;
        const bool partial = !(e.area.south <= cdb13::extent(e.source).south && e.area.north >= cdb13::extent(e.source).north &&
                               e.area.west <= cdb13::extent(e.source).west && e.area.east >= cdb13::extent(e.source).east);
        for (const LightPoint& lp : pt->lights) {
            if (partial && !(lp.lat >= e.area.south && lp.lat < e.area.north && lp.lon >= e.area.west && lp.lon < e.area.east))
                continue;
            // In range along the ground, not in a straight line (see ModelView::light_distance).
            const double chord = length(normalize(lp.light.position) - cam_down);
            if (chord > chord_range || !frustum.intersects_sphere(lp.light.position, 1.0)) continue;
            d.light_list.push_back(lp.light);
            LightInstance& li = d.light_list.back();
            li.distance = float(length(lp.light.position - camera.position));
            if (chord > chord_fade) li.fade = float((chord_range - chord) / (chord_range - chord_fade));
        }
        for (const Point& p : pt->points) {
            if (partial && !(p.lat >= e.area.south && p.lat < e.area.north && p.lon >= e.area.west && p.lon < e.area.east))
                continue;
            const double dist = length(p.position - camera.position);
            if (dist < view.near_distance || dist > view.far_distance) continue;
            // Only models in view and big enough to see are wanted (and kept).
            const double pixels = 2.0 * double(p.size) * pixel_scale / std::max(dist, 1e-3);
            if (pixels < view.min_pixels) continue;
            if (!frustum.intersects_sphere(p.position, 2.0 * double(p.size))) continue;
            ++s.points;
            ModelSlot& slot = *p.model;
            const int st = slot.state.load(std::memory_order_acquire);
            slot.last_used.store(d.frame, std::memory_order_relaxed);
            const int want = detail_bucket(pixels);
            if (st == kReady) {
                const auto mesh = std::atomic_load(&slot.mesh);
                if (!mesh) continue;
                if (want > slot.detail.load() && !slot.upgrading.load()) upgrades.push_back({dist, p.model, want});
                if (mesh->indices.empty()) continue;
                if (!frustum.intersects_sphere(p.position, double(mesh->radius) * p.scale)) continue;
                ModelInstance inst;
                inst.mesh = mesh;
                inst.position = p.position;
                inst.axes = p.axes;
                inst.id = p.id;
                inst.distance = float(dist);
                d.instances.push_back(std::move(inst));
            } else if (st == kIdle) {
                to_load.push_back({dist, p.model, want});
            } else if (st == kLoading) {
                ++s.waiting_for_model;
            }
        }
    }

    // Surfaces laid on the terrain: runways, roads, water, ...
    for (std::size_t li = 0; li < d.surfaces.size(); ++li) {
        SurfaceLayer& layer = *d.surfaces[li];
        if (!(layer.network ? view.networks : view.tiled_2d)) continue;
        const double range = layer.network ? view.network_distance : view.far_distance;
        std::vector<cdb13::TileAddress> tiles;
        for (const cdb13::TileAddress& t : layer.tree)
            if (t.lod == cdb13::kMinLod) Impl::select_surface(layer, t, std::nullopt, camera, range, tiles);
        TileSet drawn;
        const auto draw = [&](const cdb13::TileAddress& t) {  // false if the tile is not loaded
            const auto it = layer.slots.find(t);
            if (it == layer.slots.end() || it->second->state.load(std::memory_order_acquire) != kReady) return false;
            ModelSlot& slot = *it->second;
            slot.last_used.store(d.frame, std::memory_order_relaxed);
            const auto mesh = std::atomic_load(&slot.mesh);
            if (!mesh) return false;
            if (!drawn.insert(t).second || mesh->indices.empty()) return true;
            if (!view.surfaces_out_of_view && !frustum.intersects_sphere(slot.anchor, double(mesh->radius))) return true;
            ModelInstance inst;
            inst.surface = true;
            inst.mesh = mesh;
            inst.position = slot.anchor;
            inst.axes = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            // Power lines hang in the air; everything else lies on the terrain.
            inst.draped = !layer.network || layer.network->dataset != cdb13::kPowerLineNetwork;
            inst.drape_order = layer.drape_order;
            inst.id = (std::uint64_t(TileAddressHash{}(t)) * 31u + li) ^ 0x5bd1e995u;
            // To the nearest point it can have: the anchor of a large tile may be far away.
            inst.distance = float(std::max(0.0, length(slot.anchor - camera.position) - double(mesh->radius)));
            d.instances.push_back(std::move(inst));
            ++(layer.network ? s.networks : s.tiled_2d);
            return true;
        };
        for (const cdb13::TileAddress& t : tiles) {
            auto& slot = layer.slots[t];
            if (!slot) {
                slot = std::make_shared<ModelSlot>();
                slot->surface = &layer;
                slot->tile = t;
            }
            if (slot->state.load(std::memory_order_acquire) == kIdle)
                to_load.push_back({0.0, slot, 0});  // first: few and large
            // Until a finer tile is loaded, the coarser one it replaces stays.
            for (std::optional<cdb13::TileAddress> at = t; at && !draw(*at);) at = cdb13::parent_tile(*at);
        }
    }

    // Models still to load, nearest first (a few hundred a frame).
    std::sort(to_load.begin(), to_load.end(), [](const Wanted& a, const Wanted& b) { return a.distance < b.distance; });
    std::size_t queued_now = 0;
    std::size_t queue_room;
    {
        std::lock_guard<std::mutex> lock(d.m);
        queue_room = d.jobs.size() < 600 ? 600 - d.jobs.size() : 0;  // a long queue only holds stale wishes
    }
    for (const Wanted& w : to_load) {
        if (queued_now >= std::min<std::size_t>(400, queue_room)) break;
        int expected = kIdle;
        if (!w.slot->state.compare_exchange_strong(expected, kLoading)) continue;
        ++queued_now;
        w.slot->detail.store(w.detail);
        const std::shared_ptr<ModelSlot> slot = w.slot;
        d.enqueue(-w.distance, [&d, slot] { d.load_model(slot); });
    }
    // Loaded models that now look bigger get a finer version (behind new ones).
    std::sort(upgrades.begin(), upgrades.end(), [](const Wanted& a, const Wanted& b) { return a.distance < b.distance; });
    for (const Wanted& w : upgrades) {
        if (queued_now >= std::min<std::size_t>(400, queue_room)) break;
        bool expected = false;
        if (!w.slot->upgrading.compare_exchange_strong(expected, true)) continue;
        ++queued_now;
        w.slot->detail.store(w.detail);
        const std::shared_ptr<ModelSlot> slot = w.slot;
        d.enqueue(-w.distance - 1.0e7, [&d, slot] { d.load_model(slot); });
    }
    s.waiting_for_model += to_load.size();

    // Draped surfaces from the lowest up, then the rest, nearest first.
    std::sort(d.instances.begin(), d.instances.end(), [](const ModelInstance& a, const ModelInstance& b) {
        if (a.draped != b.draped) return a.draped;
        if (a.draped && a.drape_order != b.drape_order) return a.drape_order < b.drape_order;
        return a.distance < b.distance;
    });
    if (d.instances.size() > view.max_instances) d.instances.resize(view.max_instances);
    s.instances = d.instances.size();
    s.lights_in_range = d.light_list.size();
    // Lights that overlap on screen are drawn as one; if there are still too
    // many, the merge cell grows until they fit.
    if (!d.light_list.empty() && view.light_merge_pixels > 0.0) {
        const int h = std::max(camera.viewport_height, 1);
        const int w = std::max(int(std::lround(h * camera.aspect)), 1);
        const Mat4d vp = camera.projection() * camera.view();
        std::vector<LightInstance>& merged = d.merged_lights;
        double cell = view.light_merge_pixels;
        // Too many to start with: begin with a bigger cell than the wanted one, to save passes.
        if (d.light_list.size() > view.max_lights)
            cell *= std::sqrt(double(d.light_list.size()) / double(std::max<std::size_t>(view.max_lights, 1)));
        for (int pass = 0; pass < 8; ++pass) {
            merge_lights(d.light_list, vp, w, h, cell, d.merge_scratch, merged);
            if (merged.size() <= view.max_lights) break;
            cell *= std::max(1.5, 1.1 * std::sqrt(double(merged.size()) / double(std::max<std::size_t>(view.max_lights, 1))));
        }
        d.light_list.swap(merged);
    }
    // Over the cap even after merging (flashing and directional lights do not
    // merge): the nearest stay. The order of the rest does not matter, lights add up.
    if (d.light_list.size() > view.max_lights) {
        std::nth_element(d.light_list.begin(), d.light_list.begin() + std::ptrdiff_t(view.max_lights), d.light_list.end(),
                         [](const LightInstance& a, const LightInstance& b) { return a.distance < b.distance; });
        d.light_list.resize(view.max_lights);
    }
    s.lights = d.light_list.size();

    // Drop meshes not used for a while when over the budget. The scan visits
    // every loaded model, so it runs twice a second, not every frame.
    std::lock_guard<std::mutex> lock(d.m);
    s.meshes = meshes;
    s.textures = textures;
    if (d.frame % 30 == 0) {
        std::size_t bytes = 0, count = 0;
        std::vector<ModelSlot*> old;
        std::unordered_map<const MeshTexture*, std::size_t> users;  // texture -> meshes holding it
        const auto count_slot = [&](const std::shared_ptr<ModelSlot>& slot) {
            if (slot->state.load() != kReady) return;
            const auto mesh = std::atomic_load(&slot->mesh);
            if (!mesh) return;
            bytes += mesh->memory_bytes();
            for (const auto& t : mesh->textures)
                if (t && users[t.get()]++ == 0) bytes += t->rgba.size();
            ++count;
            if (slot->last_used.load() + 120 < d.frame) old.push_back(slot.get());
        };
        for (auto& [key, slot] : d.slots) count_slot(slot);
        for (auto& layer : d.surfaces)
            for (auto& [tile, slot] : layer->slots) count_slot(slot);
        s.meshes = count;
        if (bytes > d.options.mesh_budget_bytes) {
            std::sort(old.begin(), old.end(), [](ModelSlot* a, ModelSlot* b) { return a->last_used < b->last_used; });
            for (ModelSlot* slot : old) {
                if (bytes <= d.options.mesh_budget_bytes) break;
                if (slot->upgrading.load()) continue;
                const auto mesh = std::atomic_load(&slot->mesh);
                bytes -= mesh->memory_bytes();
                for (const auto& t : mesh->textures)
                    if (t && --users[t.get()] == 0) bytes -= t->rgba.size();
                std::atomic_store(&slot->mesh, std::shared_ptr<const ModelMesh>());
                slot->detail.store(0);
                slot->state.store(kIdle);
            }
        }
        s.textures = users.size();
        for (auto it = d.textures.begin(); it != d.textures.end();)
            it = it->second.expired() ? d.textures.erase(it) : std::next(it);
    }
    s.queued = d.jobs.size() + d.running;
    s.failed_total = d.failed_total;
    s.last_error = d.last_error;
    return d.instances;
}

ModelStats ModelLayer::stats() const { return impl_->last_stats; }

const std::vector<LightInstance>& ModelLayer::lights() const { return impl_->light_list; }

void ModelLayer::wait_idle() const {
    std::unique_lock<std::mutex> lock(impl_->m);
    impl_->idle_cv.wait(lock, [&] { return impl_->jobs.empty() && impl_->running == 0; });
}

}  // namespace ogccdb::runtime
