// Tests of the engine plugin's plain C++ helpers (plugins/OgcCdbTerrain).
#include <gtest/gtest.h>

#include <array>
#include <functional>

#include "OgcCdbGeoFrame.h"
#include "OgcCdbTileResidency.h"
#include "ogccdb/runtime/geodesy.hpp"

using OgcCdb::GeoFrame;
using OgcCdb::TileKey;
using OgcCdb::TileResidency;

namespace {
void expect_near3(const double* a, std::initializer_list<double> b, double tol) {
    int i = 0;
    for (double v : b) EXPECT_NEAR(a[i++], v, tol) << "component " << (i - 1);
}
}  // namespace

TEST(GeoFrame, MatchesTheRuntimeGeodesy) {
    double p[3];
    GeoFrame::GeodeticToEcef(39.5, 32.5, 850.0, p);
    const auto q = ogccdb::runtime::geodetic_to_ecef({39.5, 32.5, 850.0});
    expect_near3(p, {q.x, q.y, q.z}, 1e-6);
}

TEST(GeoFrame, EcefToGeodeticInvertsGeodeticToEcef) {
    for (const auto& g : {std::array<double, 3>{39.5, 32.5, 850.0}, std::array<double, 3>{-33.9, 151.2, -30.0},
                          std::array<double, 3>{89.9, -120.0, 8000.0}, std::array<double, 3>{0.0, 179.99, 0.0}}) {
        double p[3], lat = 0, lon = 0, h = 0;
        GeoFrame::GeodeticToEcef(g[0], g[1], g[2], p);
        GeoFrame::EcefToGeodetic(p, lat, lon, h);
        EXPECT_NEAR(lat, g[0], 1e-9);
        EXPECT_NEAR(lon, g[1], 1e-9);
        EXPECT_NEAR(h, g[2], 1e-4);
    }
}

TEST(GeoFrame, AxesAreEastSouthUpInCentimetres) {
    const GeoFrame f = GeoFrame::At(47.5, 8.5, 400.0);
    double ecef[3], e[3];

    f.PositionToEngine(f.Origin, e);
    expect_near3(e, {0, 0, 0}, 1e-9);

    GeoFrame::GeodeticToEcef(47.5, 8.5, 500.0, ecef);  // 100 m up
    f.PositionToEngine(ecef, e);
    expect_near3(e, {0, 0, 10000.0}, 1e-3);

    GeoFrame::GeodeticToEcef(47.501, 8.5, 400.0, ecef);  // north: negative y
    f.PositionToEngine(ecef, e);
    EXPECT_NEAR(e[0], 0.0, 1.0);
    EXPECT_NEAR(e[1], -11119.0, 20.0);  // ~111 m per 0.001 degree
    EXPECT_LT(e[2], 0.0);               // the earth curves away, slightly

    GeoFrame::GeodeticToEcef(47.5, 8.501, 400.0, ecef);  // east: positive x
    f.PositionToEngine(ecef, e);
    EXPECT_NEAR(e[0], 7535.0, 5.0);  // ~75 m per 0.001 degree at 47.5 N
    EXPECT_NEAR(e[1], 0.0, 1.0);
}

TEST(GeoFrame, RoundTrips) {
    const GeoFrame f = GeoFrame::At(-33.9, 151.2, 0.0);
    const double engine[3] = {123456.0, -98765.0, 4321.0};
    double ecef[3], back[3];
    f.PositionToEcef(engine, ecef);
    f.PositionToEngine(ecef, back);
    expect_near3(back, {engine[0], engine[1], engine[2]}, 1e-4);

    const double dir[3] = {0.6, 0.0, -0.8};
    f.DirectionToEcef(dir, ecef);
    f.DirectionToEngine(ecef, back);
    expect_near3(back, {0.6, 0.0, -0.8}, 1e-12);

    // Directions keep their length; offsets are scaled to centimetres.
    const double up[3] = {f.Up[0], f.Up[1], f.Up[2]};
    f.DirectionToEngine(up, back);
    expect_near3(back, {0, 0, 1}, 1e-12);
    f.OffsetToEngine(up, back);
    expect_near3(back, {0, 0, 100}, 1e-9);
}

TEST(TileResidency, ShowsANewSetOnlyWhenAllOfItIsUploaded) {
    TileResidency r;
    const TileKey a{47, 8, 0, 0, 0}, b{47, 8, 1, 0, 0}, c{47, 8, 1, 0, 1};

    // Frame 1: one tile, uploaded: shown.
    ASSERT_EQ(r.Missing({a}, 8), (std::vector<std::size_t>{0}));
    r.Add(a);
    auto ch = r.Apply({a});
    EXPECT_TRUE(ch.Switched);
    ASSERT_EQ(ch.Show.size(), 1u);
    EXPECT_TRUE(r.IsShown(a));

    // Frame 2: a refines into b and c; only one upload allowed this frame.
    const std::vector<TileKey> refined{b, c};
    const auto missing = r.Missing(refined, 1);
    ASSERT_EQ(missing, (std::vector<std::size_t>{0}));
    r.Add(b);
    ch = r.Apply(refined);
    EXPECT_FALSE(ch.Switched);  // c is missing: keep a on screen
    EXPECT_TRUE(ch.Show.empty());
    EXPECT_TRUE(ch.Hide.empty());
    EXPECT_TRUE(r.IsShown(a));
    EXPECT_FALSE(r.IsShown(b));

    // Frame 3: c uploaded: switch to {b, c}, a hidden but kept.
    ASSERT_EQ(r.Missing(refined, 1), (std::vector<std::size_t>{1}));
    r.Add(c);
    ch = r.Apply(refined);
    EXPECT_TRUE(ch.Switched);
    EXPECT_EQ(ch.Show.size(), 2u);
    ASSERT_EQ(ch.Hide.size(), 1u);
    EXPECT_EQ(ch.Hide[0], a);
    EXPECT_TRUE(ch.Evict.empty());
    EXPECT_TRUE(r.IsUploaded(a));

    // Frame 4: back to a: no upload needed.
    EXPECT_TRUE(r.Missing({a}, 8).empty());
    ch = r.Apply({a});
    EXPECT_TRUE(ch.Switched);
    EXPECT_EQ(ch.Show.size(), 1u);
    EXPECT_EQ(ch.Hide.size(), 2u);
}

TEST(TileResidency, EvictsTheHiddenTilesSeenLongestAgo) {
    TileResidency r(2);
    std::vector<TileKey> keys;
    for (int i = 0; i < 5; ++i) keys.push_back({47, 8, 3, 0, i});
    for (const TileKey& k : keys) {  // each shown for one frame, in turn
        r.Add(k);
        r.Apply({k});
    }
    const auto ch = r.Apply({});
    // Two hidden tiles may stay: the last two shown. keys[0] and keys[1] went
    // in earlier frames, keys[2] goes now.
    ASSERT_EQ(ch.Evict.size(), 1u);
    EXPECT_EQ(ch.Evict[0], keys[2]);
    EXPECT_FALSE(r.IsUploaded(keys[0]));
    EXPECT_FALSE(r.IsUploaded(keys[1]));
    EXPECT_FALSE(r.IsUploaded(keys[2]));
    EXPECT_TRUE(r.IsUploaded(keys[3]));
    EXPECT_TRUE(r.IsUploaded(keys[4]));
}

TEST(TileResidency, NeverEvictsATileThatIsWaitingToBeShown) {
    TileResidency r(0);
    const TileKey b{47, 8, 1, 0, 0}, c{47, 8, 1, 0, 1};
    r.Add(b);  // uploaded, waiting for c
    const auto ch = r.Apply({b, c});
    EXPECT_FALSE(ch.Switched);
    EXPECT_TRUE(ch.Evict.empty());
    EXPECT_TRUE(r.IsUploaded(b));
}

TEST(TileResidency, CoversFollowsTheTileTree) {
    using OgcCdb::Covers;
    using OgcCdb::Overlaps;
    EXPECT_TRUE(Covers({47, 8, -3, 0, 0}, {47, 8, 5, 17, 30}));  // a negative LOD covers its geocell
    EXPECT_FALSE(Covers({47, 8, -3, 0, 0}, {47, 9, 5, 17, 30}));
    EXPECT_TRUE(Covers({47, 8, 1, 1, 0}, {47, 8, 3, 5, 2}));     // (5 >> 2, 2 >> 2) = (1, 0)
    EXPECT_FALSE(Covers({47, 8, 1, 1, 1}, {47, 8, 3, 5, 2}));
    EXPECT_FALSE(Covers({47, 8, 3, 5, 2}, {47, 8, 1, 1, 0}));    // finer never covers coarser
    EXPECT_TRUE(Overlaps({47, 8, 3, 5, 2}, {47, 8, 1, 1, 0}));
    EXPECT_FALSE(Overlaps({47, 8, 2, 0, 0}, {47, 8, 2, 0, 1}));  // neighbours
}

TEST(TileResidency, NewTilesAppearWithoutWaitingForOtherRegions) {
    // The camera turns: a stays where it was and refines into b, c; x comes into view.
    TileResidency r;
    const TileKey a{47, 8, 1, 0, 0}, b{47, 8, 2, 0, 0}, c{47, 8, 2, 0, 1}, x{47, 8, 1, 1, 1}, gone{47, 8, 1, 0, 1};
    r.Add(a);
    r.Add(gone);
    ASSERT_TRUE(r.Apply({a, gone}).Switched);

    r.Add(b);
    r.Add(x);  // c is not uploaded yet
    auto ch = r.Apply({b, c, x});
    EXPECT_FALSE(ch.Switched);
    EXPECT_TRUE(r.IsShown(a));      // waits for c
    EXPECT_FALSE(r.IsShown(b));
    EXPECT_TRUE(r.IsShown(x));      // nothing was shown there: at once
    EXPECT_FALSE(r.IsShown(gone));  // out of view: hidden at once
    EXPECT_TRUE(r.IsUploaded(gone));

    r.Add(c);
    ch = r.Apply({b, c, x});
    EXPECT_TRUE(ch.Switched);
    EXPECT_FALSE(r.IsShown(a));
    EXPECT_TRUE(r.IsShown(b));
    EXPECT_TRUE(r.IsShown(c));
    EXPECT_TRUE(r.IsShown(x));
}

TEST(TileResidency, ShownTilesNeverOverlap) {
    // Random walks over a small tree: whatever is drawn and uploaded, no two shown tiles overlap.
    std::vector<TileKey> all;
    for (int lod = 0; lod <= 3; ++lod) {
        for (int u = 0; u < (1 << lod); ++u) {
            for (int rr = 0; rr < (1 << lod); ++rr) all.push_back({47, 8, lod, u, rr});
        }
    }
    unsigned seed = 7;
    auto next = [&] { return seed = seed * 1103515245u + 12345u; };
    TileResidency r(8);
    for (int frame = 0; frame < 400; ++frame) {
        // A random cut through the tree as the drawn set.
        std::vector<TileKey> drawn;
        std::function<void(TileKey)> cut = [&](TileKey t) {
            if (t.Lod < 3 && next() % 3 != 0) {
                for (int k = 0; k < 4; ++k) cut({47, 8, t.Lod + 1, 2 * t.U + k / 2, 2 * t.R + k % 2});
            } else if (next() % 5 != 0) {  // some of it out of view
                drawn.push_back(t);
            }
        };
        cut({47, 8, 0, 0, 0});
        for (std::size_t i : r.Missing(drawn, static_cast<int>(next() % 4))) r.Add(drawn[i]);
        r.Apply(drawn);
        std::vector<TileKey> shown;
        for (const TileKey& k : all) {
            if (r.IsShown(k)) shown.push_back(k);
        }
        for (std::size_t i = 0; i < shown.size(); ++i) {
            for (std::size_t j = i + 1; j < shown.size(); ++j) {
                ASSERT_FALSE(OgcCdb::Overlaps(shown[i], shown[j])) << "frame " << frame;
            }
        }
    }
}
