#include "ogccdb/runtime/model_mesh.hpp"

#include <algorithm>
#include <cmath>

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

struct Builder {
    const ExternalLoader& load;
    ModelMesh& mesh;

    void add_face(const openflight::Model& m, const openflight::Face& f, const Matrix& t) {
        if (f.vertices.size() < 3 || f.transparency > 58982) return;  // > 90 % clear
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
        openflight::Color c = f.color;
        if (f.texture >= 0) ++mesh.textured_faces;
        // The packed colour is only meaningful when the face carries one; models
        // that colour from the palette or from a texture give black or white here.
        // Until those are drawn, show a neutral wall colour instead.
        const bool dark = int(c.r) + c.g + c.b < 45;
        const bool white = c.r > 235 && c.g > 235 && c.b > 235;
        if (dark || (f.texture >= 0 && white)) c = {185, 180, 170, c.a};
        const auto base = std::uint32_t(mesh.positions.size() / 3);
        for (std::size_t i = 0; i < p.size(); ++i) {
            for (int k = 0; k < 3; ++k) mesh.positions.push_back(float(p[i][std::size_t(k)]));
            mesh.normals.insert(mesh.normals.end(), {float(nx), float(ny), float(nz)});
            const openflight::Vertex& v = m.vertices[f.vertices[i]];
            const bool vertex_ok = f.texture < 0 && v.color && int(v.color->r) + v.color->g + v.color->b >= 45;
            const openflight::Color vc = vertex_ok ? *v.color : c;
            mesh.colors.insert(mesh.colors.end(), {vc.r, vc.g, vc.b, 255});
            mesh.radius = std::max(mesh.radius, float(std::sqrt(p[i][0] * p[i][0] + p[i][1] * p[i][1] + p[i][2] * p[i][2])));
        }
        for (std::uint32_t i = 1; i + 1 < p.size(); ++i) mesh.indices.insert(mesh.indices.end(), {base, base + i, base + i + 1});
    }

    void walk(const openflight::Model& m, const std::vector<openflight::Node>& nodes, const Matrix& parent, int depth) {
        // Of several LOD nodes under one parent, the one switched in closest.
        const openflight::Node* best = nullptr;
        for (const openflight::Node& n : nodes)
            if (n.kind == openflight::Node::Kind::lod && (!best || n.switch_out < best->switch_out)) best = &n;
        for (const openflight::Node& n : nodes) {
            if (n.kind == openflight::Node::Kind::lod && &n != best) continue;
            Matrix t = parent;
            if (n.matrix) {
                Matrix local;
                for (std::size_t i = 0; i < 16; ++i) local[i] = double((*n.matrix)[i]);
                t = multiply(local, parent);
            }
            for (const openflight::Face& f : n.faces) add_face(m, f, t);
            if (n.kind == openflight::Node::Kind::external && !n.external_path.empty() && load && depth < 4) {
                if (const auto ext = load(n.external_path)) walk(*ext, ext->nodes, t, depth + 1);
            }
            walk(m, n.children, t, depth);
        }
    }
};

}  // namespace

ModelMesh build_model_mesh(const openflight::Model& model, const ExternalLoader& load) {
    ModelMesh mesh;
    Builder b{load, mesh};
    b.walk(model, model.nodes, kIdentity, 0);
    return mesh;
}

}  // namespace ogccdb::runtime
