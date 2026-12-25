#include "ogccdb/runtime/vector_mesh.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "attributes.hpp"
#include "ogccdb/cdb13/tile.hpp"
#include "ogccdb/runtime/geodesy.hpp"

namespace ogccdb::runtime {

namespace {

using Color = std::array<std::uint8_t, 3>;

struct Look {
    Color color;
    double width;  // metres, where WGP is missing
};

Look look_of(int dataset) {
    switch (dataset) {
        case cdb13::kRoadNetwork: return {{96, 96, 98}, 7.0};
        case cdb13::kRailRoadNetwork: return {{112, 92, 76}, 4.0};
        case cdb13::kPowerLineNetwork: return {{58, 58, 62}, 6.0};
        default: return {{58, 98, 132}, 8.0};  // HydrographyNetwork
    }
}

constexpr double kDefaultLineHeight = 15.0;  // power lines without HGT, metres
constexpr double kWireWidth = 0.15, kPostWidth = 0.5;

struct P2 {
    double x = 0, y = 0;  // metres east and north of the tile's south-west corner
};
P2 operator+(P2 a, P2 b) { return {a.x + b.x, a.y + b.y}; }
P2 operator-(P2 a, P2 b) { return {a.x - b.x, a.y - b.y}; }
P2 operator*(P2 a, double s) { return {a.x * s, a.y * s}; }
double norm(P2 a) { return std::hypot(a.x, a.y); }

/// How the Z values of one feature count (Requirement 111).
struct ZRule {
    bool absolute = false;  // Z alone, not on top of the terrain
    double raise = 0.0;     // metres on top
};

class Builder {
public:
    Builder(const cdb13::VectorTile& t, const GroundHeight& ground, double spacing)
        : ground_(ground), spacing_(std::max(spacing, 0.5)) {
        const cdb13::GeoExtent e = cdb13::extent(t.tile);
        south_ = e.south;
        west_ = e.west;
        // Metres per degree on a sphere: 0.3 % off the ellipsoid, only widths
        // and spacings see it (positions go back to degrees the same way).
        my_ = kMeanEarthRadius * kDegToRad;
        mx_ = my_ * std::cos((e.south + e.north) / 2 * kDegToRad);
        const double lat = (e.south + e.north) / 2, lon = (e.west + e.east) / 2;
        out_.anchor = geodetic_to_ecef({lat, lon, height(lat, lon)});
    }

    P2 local(const cdb13::Position& p) const { return {(p.lon - west_) * mx_, (p.lat - south_) * my_}; }

    /// A vertex at `p`, `z` metres by `rule`. The colour goes with it.
    std::uint32_t vertex(P2 p, double z, const ZRule& rule, Color c) {
        const double lat = south_ + p.y / my_, lon = west_ + p.x / mx_;
        const double h = (rule.absolute ? 0.0 : height(lat, lon)) + z + rule.raise;
        const Vec3d at = geodetic_to_ecef({lat, lon, h}) - out_.anchor;
        const Vec3d up = ellipsoid_up(lat, lon);
        ModelMesh& m = out_.mesh;
        const auto id = std::uint32_t(m.positions.size() / 3);
        for (double v : {at.x, at.y, at.z}) m.positions.push_back(float(v));
        for (double v : {up.x, up.y, up.z}) m.normals.push_back(float(v));
        for (std::uint8_t v : c) m.colors.push_back(v);
        m.colors.push_back(255);
        m.uvs.insert(m.uvs.end(), {0.0f, 0.0f});
        m.radius = std::max(m.radius, float(length(at)));
        return id;
    }
    void quad(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        out_.mesh.indices.insert(out_.mesh.indices.end(), {a, b, c, a, c, d});
    }

    /// `line` in local metres, without repeated points, cut every spacing.
    struct Station {
        P2 at;
        double z = 0;
        P2 side;             // unit vector to the right, longer at a bend (miter)
        bool corner = false;  // a vertex of the feature, not a cut
    };
    std::vector<Station> stations(const std::vector<cdb13::Position>& line, bool has_z) const {
        std::vector<Station> pts;
        for (const cdb13::Position& p : line) {
            Station s;
            s.at = local(p);
            s.z = has_z && std::abs(p.z) < 10000.0 ? p.z : 0.0;  // 99999: no value, as for points
            s.corner = true;
            if (pts.empty() || norm(s.at - pts.back().at) > 0.01) pts.push_back(s);
        }
        if (pts.size() < 2) return {};
        std::vector<Station> out;
        const auto right = [&](std::size_t i) {  // of segment i
            const P2 d = pts[i + 1].at - pts[i].at;
            const double l = norm(d);
            return P2{d.y / l, -d.x / l};
        };
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const P2 before = right(i > 0 ? i - 1 : 0), after = right(std::min(i, pts.size() - 2));
            P2 mid = before + after;
            const double l = norm(mid);
            // Miter joint, at most twice the width at sharp bends.
            const double cos_half = l / 2;
            pts[i].side = l > 1e-6 ? mid * (1.0 / l / std::max(cos_half, 0.5)) : after;
            if (i > 0) {
                const P2 d = pts[i].at - pts[i - 1].at;
                const int n = std::max(1, int(std::ceil(norm(d) / spacing_)));
                for (int k = 1; k < n; ++k) {
                    const double f = double(k) / n;
                    out.push_back({pts[i - 1].at + d * f, pts[i - 1].z + (pts[i].z - pts[i - 1].z) * f, before, false});
                }
            }
            out.push_back(pts[i]);
        }
        return out;
    }

    void ribbon(const std::vector<Station>& line, double width, const ZRule& rule, Color c) {
        const int columns = std::max(1, int(std::ceil(width / spacing_)));
        std::vector<std::uint32_t> row, last;
        for (const Station& s : line) {
            row.clear();
            for (int k = 0; k <= columns; ++k) row.push_back(vertex(s.at + s.side * (width * (double(k) / columns - 0.5)), s.z, rule, c));
            // Counter-clockwise from above: left to right, then forward.
            for (int k = 0; !last.empty() && k < columns; ++k) quad(last[std::size_t(k)], last[std::size_t(k) + 1], row[std::size_t(k) + 1], row[std::size_t(k)]);
            last = row;
        }
    }

    /// A thin strip standing on edge, seen from the side (a wire or a post from
    /// far away): from `a` to `b`, `half` to both sides along `d` (horizontal)
    /// and `dz` (vertical).
    void strip(P2 a, double za, P2 b, double zb, P2 d, double dz, const ZRule& rule, Color c) {
        quad(vertex(a - d, za - dz, rule, c), vertex(a + d, za + dz, rule, c), vertex(b + d, zb + dz, rule, c), vertex(b - d, zb - dz, rule, c));
    }

    /// Two wires on posts (CDB 3.2 Vol 2 Annex A §A.2.4, the generic power line
    /// of a feature without a model; CDB 1.3 has no text on it).
    void power_line(const std::vector<Station>& line, double apart, double height, ZRule rule, Color c) {
        ZRule top = rule;
        top.raise += height;
        const Station* last = nullptr;
        for (const Station& s : line) {
            if (!s.corner) continue;  // wires go straight from post to post
            for (const double e : {-0.5, 0.5}) {
                const P2 foot = s.at + s.side * (apart * e);
                for (const P2 d : {P2{kPostWidth / 2, 0}, P2{0, kPostWidth / 2}}) {
                    ZRule low = rule;
                    const std::uint32_t a = vertex(foot - d, s.z, low, c), b = vertex(foot + d, s.z, low, c);
                    const std::uint32_t t1 = vertex(foot + d, s.z, top, c), t0 = vertex(foot - d, s.z, top, c);
                    quad(a, b, t1, t0);
                }
                if (last) {
                    const P2 from = last->at + last->side * (apart * e);
                    const P2 run = foot - from;
                    const double l = std::max(norm(run), 1e-6);
                    strip(from, last->z, foot, s.z, P2{run.y / l, -run.x / l} * (kWireWidth / 2), 0.0, top, c);
                    strip(from, last->z, foot, s.z, {}, kWireWidth / 2, top, c);
                }
            }
            last = &s;
        }
    }

    /// Fills a polygon by horizontal slabs between its vertices and every
    /// spacing: in each slab the edges that cross it, sorted, bound the inside
    /// in pairs (even-odd rule), so holes need no special care.
    void polygon(const cdb13::Polygon& poly, bool has_z, const ZRule& rule, Color c) {
        struct Edge {
            P2 low, high;
        };
        std::vector<Edge> edges;
        std::vector<double> ys;
        double z_sum = 0;
        std::size_t z_count = 0;
        const auto add_ring = [&](const std::vector<cdb13::Position>& ring) {
            for (std::size_t i = 0; i < ring.size(); ++i) {
                const P2 a = local(ring[i]), b = local(ring[(i + 1) % ring.size()]);
                ys.push_back(a.y);
                if (a.y < b.y) edges.push_back({a, b});
                if (a.y > b.y) edges.push_back({b, a});
                if (has_z && std::abs(ring[i].z) < 10000.0) z_sum += ring[i].z, ++z_count;
            }
        };
        add_ring(poly.outer);
        for (const auto& h : poly.holes) add_ring(h);
        if (edges.empty()) return;
        const double z = z_count ? z_sum / double(z_count) : 0.0;  // one height: networks lie flat or on the ground
        std::sort(ys.begin(), ys.end());
        for (double y = std::ceil(ys.front() / spacing_) * spacing_, top = ys.back(); y < top; y += spacing_) ys.push_back(y);
        std::sort(ys.begin(), ys.end());
        std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return a.low.y < b.low.y; });
        std::vector<Edge> active;
        std::size_t next = 0;
        const auto x_at = [](const Edge& e, double y) {
            return e.low.x + (e.high.x - e.low.x) * std::clamp((y - e.low.y) / (e.high.y - e.low.y), 0.0, 1.0);
        };
        double y0 = ys.front();
        for (const double y1 : ys) {
            if (y1 - y0 < 0.01) continue;  // slabs under 1 cm join the next
            const double ym = (y0 + y1) / 2;
            while (next < edges.size() && edges[next].low.y < ym) active.push_back(edges[next++]);
            active.erase(std::remove_if(active.begin(), active.end(), [&](const Edge& e) { return e.high.y <= ym; }), active.end());
            std::sort(active.begin(), active.end(), [&](const Edge& a, const Edge& b) { return x_at(a, ym) < x_at(b, ym); });
            for (std::size_t i = 0; i + 1 < active.size(); i += 2) {
                const double l0 = x_at(active[i], y0), r0 = x_at(active[i + 1], y0);
                const double l1 = x_at(active[i], y1), r1 = x_at(active[i + 1], y1);
                const int n = std::max(1, int(std::ceil(std::max(r0 - l0, r1 - l1) / spacing_)));
                std::uint32_t low = vertex({l0, y0}, z, rule, c), high = vertex({l1, y1}, z, rule, c);
                for (int k = 1; k <= n; ++k) {
                    const double f = double(k) / n;
                    const std::uint32_t low2 = vertex({l0 + (r0 - l0) * f, y0}, z, rule, c);
                    const std::uint32_t high2 = vertex({l1 + (r1 - l1) * f, y1}, z, rule, c);
                    quad(low, low2, high2, high);
                    low = low2, high = high2;
                }
            }
            y0 = y1;
        }
    }

    VectorMesh finish() {
        ModelMesh& m = out_.mesh;
        if (!m.indices.empty()) m.batches = {{0, std::uint32_t(m.indices.size()), -1}};
        return std::move(out_);
    }

private:
    double height(double lat, double lon) const { return ground_ ? ground_(lat, lon).value_or(0.0) : 0.0; }

    const GroundHeight& ground_;
    double spacing_;
    double south_ = 0, west_ = 0, mx_ = 1, my_ = 1;
    VectorMesh out_;
};

}  // namespace

VectorMesh build_vector_mesh(const cdb13::VectorTile& t, const GroundHeight& ground, double spacing) {
    Builder b(t, ground, spacing);
    const Attributes a(t);
    const Look look = look_of(t.component.dataset);
    for (std::size_t i = 0; i < t.features.size(); ++i) {
        const cdb13::VectorFeature& f = t.features[i];
        ZRule rule;
        const cdb13::FieldValue* ahgt = t.has_z ? a.get(i, "AHGT") : nullptr;
        rule.absolute = ahgt && as_bool(*ahgt);
        const double wgp = a.number(i, "WGP").value_or(0.0);
        const double width = wgp > 0 ? wgp : look.width;
        for (const auto& line : f.lines) {
            const auto stations = b.stations(line, t.has_z);
            if (t.component.dataset == cdb13::kPowerLineNetwork) {
                const double hgt = a.number(i, "HGT").value_or(0.0);
                b.power_line(stations, width, hgt > 0 ? hgt : kDefaultLineHeight, rule, look.color);
            } else {
                b.ribbon(stations, width, rule, look.color);
            }
        }
        for (const cdb13::Polygon& p : f.polygons) b.polygon(p, t.has_z, rule, look.color);
    }
    return b.finish();
}

}  // namespace ogccdb::runtime
