#include "ogccdb/runtime/model_mesh.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <utility>

namespace ogccdb::runtime {

namespace {

using Matrix = std::array<double, 16>;  // row-major, row-vector convention

constexpr Matrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

Matrix multiply(const Matrix& a, const Matrix& b) {  // a first, then b
    Matrix r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r[std::size_t(i * 4 + j)] += a[std::size_t(i * 4 + k)] * b[std::size_t(k * 4 + j)];
    return r;
}

std::array<double, 3> transform(const Matrix& m, double x, double y, double z) {
    return {x * m[0] + y * m[4] + z * m[8] + m[12], x * m[1] + y * m[5] + z * m[9] + m[13],
            x * m[2] + y * m[6] + z * m[10] + m[14]};
}

constexpr openflight::Color kNeutral{185, 180, 170, 255};

bool is_dark(const openflight::Color& c) { return int(c.r) + c.g + c.b < 45; }
bool is_white(const openflight::Color& c) { return c.r > 235 && c.g > 235 && c.b > 235; }

// Joins a path to a folder prefix ("" or ending in '/'), '/' separators.
std::string join(const std::string& prefix, std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    return prefix + p;
}

std::string folder_of(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

struct Builder {
    const ExternalLoader& load;
    const TextureLoader& load_texture;
    double max_ss;
    bool bake;
    bool keep_order;
    ModelMesh& mesh;
    std::map<const MeshTexture*, openflight::Color> average_of;

    openflight::Color average(const MeshTexture& t) {
        const auto it = average_of.find(&t);
        if (it != average_of.end()) return it->second;
        std::uint64_t sum[3] = {0, 0, 0}, n = 0;
        for (std::size_t i = 0; i + 3 < t.rgba.size(); i += 4) {
            if (t.rgba[i + 3] < 128) continue;  // cut-out texels
            for (int k = 0; k < 3; ++k) sum[k] += t.rgba[i + std::size_t(k)];
            ++n;
        }
        openflight::Color c{200, 200, 200, 255};
        if (n) c = {std::uint8_t(sum[0] / n), std::uint8_t(sum[1] / n), std::uint8_t(sum[2] / n), 255};
        return average_of[&t] = c;
    }
    // Mesh texture of each (model, palette index); -1 if it could not be loaded.
    std::map<std::pair<const openflight::Model*, int>, int> texture_of;
    std::map<const MeshTexture*, int> slot_of;
    std::map<int, std::vector<std::uint32_t>> triangles;  // by mesh texture
    // keep_order: runs of one texture in face order, by relative priority.
    std::map<int, std::vector<std::pair<int, std::vector<std::uint32_t>>>> runs;

    int texture(const openflight::Model& m, const std::string& prefix, int palette_index) {
        if (palette_index < 0 || !load_texture) return -1;
        const auto key = std::make_pair(&m, palette_index);
        const auto it = texture_of.find(key);
        if (it != texture_of.end()) return it->second;
        int slot = -1;
        for (const openflight::Texture& t : m.textures) {
            if (t.index != palette_index) continue;
            if (auto img = load_texture(join(prefix, t.file))) {
                const auto found = slot_of.find(img.get());
                if (found != slot_of.end()) {
                    slot = found->second;
                } else {
                    slot = int(mesh.textures.size());
                    slot_of[img.get()] = slot;
                    mesh.textures.push_back(std::move(img));
                }
            }
            break;
        }
        if (slot < 0) ++mesh.missing_textures;
        texture_of[key] = slot;
        return slot;
    }

    void add_face(const openflight::Model& m, const std::string& prefix, const openflight::Face& f, const Matrix& t) {
        if (f.vertices.size() < 3 || f.transparency > 58982) return;  // > 90 % clear
        if (f.flags & openflight::Face::kHidden) return;
        std::vector<std::array<double, 3>> p;
        p.reserve(f.vertices.size());
        for (std::uint32_t i : f.vertices) {
            if (i >= m.vertices.size()) return;
            const openflight::Vertex& v = m.vertices[i];
            p.push_back(transform(t, v.x, v.y, v.z));
        }
        // Newell's method: the normal of a polygon that is not exactly flat.
        double nx = 0, ny = 0, nz = 0;
        for (std::size_t i = 0; i < p.size(); ++i) {
            const auto& a = p[i];
            const auto& b = p[(i + 1) % p.size()];
            nx += (a[1] - b[1]) * (a[2] + b[2]);
            ny += (a[2] - b[2]) * (a[0] + b[0]);
            nz += (a[0] - b[0]) * (a[1] + b[1]);
        }
        const double l = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (!(l > 1e-12)) return;
        nx /= l;
        ny /= l;
        nz /= l;

        if (f.texture >= 0) ++mesh.textured_faces;
        int tex = texture(m, prefix, f.texture);
        std::optional<openflight::Color> tint;  // the baked texture's average colour
        if (bake && tex >= 0) {
            tint = average(*mesh.textures[std::size_t(tex)]);
            tex = -1;
        }
        // Face colour (Vol 6 Annex B, Face Record): with a texture it tints the
        // texture unless "texture white" is set or it is plain black or white.
        openflight::Color c = f.color;
        const bool usable = f.has_color && !is_dark(c);
        if (tex >= 0 || tint) {
            if (f.texture_white || !usable || is_white(c)) c = {255, 255, 255, c.a};
            if (tint) c = {std::uint8_t(c.r * tint->r / 255), std::uint8_t(c.g * tint->g / 255),
                           std::uint8_t(c.b * tint->b / 255), c.a};
        } else if (!usable || (f.texture >= 0 && is_white(c))) {
            c = {kNeutral.r, kNeutral.g, kNeutral.b, c.a};
        }
        const bool vertex_colours = (f.light_mode == 1 || f.light_mode == 3) && tex < 0;

        const auto base = std::uint32_t(mesh.positions.size() / 3);
        for (std::size_t i = 0; i < p.size(); ++i) {
            for (int k = 0; k < 3; ++k) mesh.positions.push_back(float(p[i][std::size_t(k)]));
            mesh.normals.insert(mesh.normals.end(), {float(nx), float(ny), float(nz)});
            const openflight::Vertex& v = m.vertices[f.vertices[i]];
            const openflight::Color vc = vertex_colours && v.color && !is_dark(*v.color) ? *v.color : c;
            mesh.colors.insert(mesh.colors.end(), {vc.r, vc.g, vc.b, 255});
            const bool uv = tex >= 0 && v.uv;
            mesh.uvs.insert(mesh.uvs.end(), {uv ? (*v.uv)[0] : 0.0f, uv ? (*v.uv)[1] : 0.0f});
            mesh.radius = std::max(mesh.radius, float(std::sqrt(p[i][0] * p[i][0] + p[i][1] * p[i][1] + p[i][2] * p[i][2])));
        }
        std::vector<std::uint32_t>* list = &triangles[tex];
        if (keep_order) {
            auto& layer = runs[f.priority];
            if (layer.empty() || layer.back().first != tex) layer.push_back({tex, {}});
            list = &layer.back().second;
        }
        auto& out = *list;
        for (std::uint32_t i = 1; i + 1 < p.size(); ++i) out.insert(out.end(), {base, base + i, base + i + 1});
    }

    void walk(const openflight::Model& m, const std::string& prefix, const std::vector<openflight::Node>& nodes,
              const Matrix& parent, int depth) {
        // Of several LOD nodes under one parent: by Significant Size when asked
        // and known, else the one switched in closest.
        const openflight::Node* best = nullptr;
        bool sized = max_ss > 0;
        for (const openflight::Node& n : nodes)
            if (n.kind == openflight::Node::Kind::lod && !(n.significant_size > 0)) sized = false;
        for (const openflight::Node& n : nodes) {
            if (n.kind != openflight::Node::Kind::lod) continue;
            if (!best) {
                best = &n;
            } else if (sized) {
                const bool fits = n.significant_size <= max_ss, best_fits = best->significant_size <= max_ss;
                if (fits != best_fits ? fits
                                      : (fits ? n.significant_size > best->significant_size
                                              : n.significant_size < best->significant_size))
                    best = &n;
            } else if (n.switch_out < best->switch_out) {
                best = &n;
            }
        }
        for (const openflight::Node& n : nodes) {
            if (n.kind == openflight::Node::Kind::lod && &n != best) continue;
            Matrix t = parent;
            if (n.matrix) {
                Matrix local;
                for (std::size_t i = 0; i < 16; ++i) local[i] = double((*n.matrix)[i]);
                t = multiply(local, parent);
            }
            for (const openflight::Face& f : n.faces) add_face(m, prefix, f, t);
            if (n.kind == openflight::Node::Kind::external && !n.external_path.empty() && load && depth < 4) {
                const std::string path = join(prefix, n.external_path);
                if (const auto ext = load(path)) {
                    // The referenced model is kept alive until the mesh is built.
                    externals.push_back(std::make_unique<openflight::Model>(std::move(*ext)));
                    const openflight::Model& e = *externals.back();
                    walk(e, folder_of(path), e.nodes, t, depth + 1);
                }
            }
            walk(m, prefix, n.children, t, depth);
        }
    }

    void finish() {
        const auto add = [this](int tex, const std::vector<std::uint32_t>& list) {
            if (list.empty()) return;
            mesh.batches.push_back({std::uint32_t(mesh.indices.size()), std::uint32_t(list.size()), tex});
            mesh.indices.insert(mesh.indices.end(), list.begin(), list.end());
        };
        if (keep_order) {
            for (const auto& [priority, layer] : runs)
                for (const auto& [tex, list] : layer) add(tex, list);
        } else {
            for (const auto& [tex, list] : triangles) add(tex, list);
        }
    }

    std::vector<std::unique_ptr<openflight::Model>> externals;
};

}  // namespace

ModelMesh build_model_mesh(const openflight::Model& model, const ExternalLoader& load, const TextureLoader& textures,
                           double max_significant_size, bool bake_textures, bool keep_face_order) {
    ModelMesh mesh;
    Builder b{load, textures, max_significant_size, bake_textures, keep_face_order, mesh, {}, {}, {}, {}, {}, {}};
    b.walk(model, "", model.nodes, kIdentity, 0);
    b.finish();
    if (bake_textures) mesh.textures.clear();
    return mesh;
}

}  // namespace ogccdb::runtime
