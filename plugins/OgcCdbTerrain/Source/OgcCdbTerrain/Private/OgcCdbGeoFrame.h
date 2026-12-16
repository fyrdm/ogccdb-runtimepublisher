#pragma once
// Conversion between ECEF (WGS-84, metres) and the engine's world frame: a
// local east-north-up frame at a chosen origin with x east, y south, z up
// (left-handed), in centimetres. Plain C++ with no engine types, so it is
// unit-tested with the runtime (tests/test_plugin_helpers.cpp).
#include <cmath>

namespace OgcCdb {

struct GeoFrame {
    static constexpr double UnitsPerMetre = 100.0;

    double Origin[3] = {0, 0, 0};  // ECEF of the origin
    double East[3] = {1, 0, 0};    // ECEF unit vectors at the origin
    double North[3] = {0, 1, 0};
    double Up[3] = {0, 0, 1};

    // WGS-84 geodetic (degrees, metres above the ellipsoid) to ECEF.
    static void GeodeticToEcef(double LatDeg, double LonDeg, double Height, double Out[3]) {
        constexpr double A = 6378137.0;
        constexpr double F = 1.0 / 298.257223563;
        constexpr double E2 = F * (2.0 - F);
        constexpr double DegToRad = 3.14159265358979323846 / 180.0;
        const double Lat = LatDeg * DegToRad, Lon = LonDeg * DegToRad;
        const double SinLat = std::sin(Lat), CosLat = std::cos(Lat);
        const double N = A / std::sqrt(1.0 - E2 * SinLat * SinLat);
        Out[0] = (N + Height) * CosLat * std::cos(Lon);
        Out[1] = (N + Height) * CosLat * std::sin(Lon);
        Out[2] = (N * (1.0 - E2) + Height) * SinLat;
    }

    // ECEF to WGS-84 geodetic (degrees, metres above the ellipsoid), by
    // fixed-point iteration on the latitude (sub-millimetre near the earth).
    static void EcefToGeodetic(const double Ecef[3], double& LatDeg, double& LonDeg, double& Height) {
        constexpr double A = 6378137.0;
        constexpr double F = 1.0 / 298.257223563;
        constexpr double E2 = F * (2.0 - F);
        constexpr double RadToDeg = 180.0 / 3.14159265358979323846;
        const double X = Ecef[0], Y = Ecef[1], Z = Ecef[2];
        const double P = std::sqrt(X * X + Y * Y);
        const double Lon = std::atan2(Y, X);
        double Lat = std::atan2(Z, P * (1.0 - E2));
        double H = 0.0;
        for (int i = 0; i < 8; ++i) {
            const double SinLat = std::sin(Lat);
            const double N = A / std::sqrt(1.0 - E2 * SinLat * SinLat);
            H = P > 1e-9 ? P / std::cos(Lat) - N : std::abs(Z) - N * (1.0 - E2);
            Lat = std::atan2(Z, P * (1.0 - E2 * N / (N + H)));
        }
        LatDeg = Lat * RadToDeg;
        LonDeg = Lon * RadToDeg;
        Height = H;
    }

    // Frame with its origin at (LatDeg, LonDeg, Height).
    static GeoFrame At(double LatDeg, double LonDeg, double Height) {
        constexpr double DegToRad = 3.14159265358979323846 / 180.0;
        const double Lat = LatDeg * DegToRad, Lon = LonDeg * DegToRad;
        const double SinLat = std::sin(Lat), CosLat = std::cos(Lat);
        const double SinLon = std::sin(Lon), CosLon = std::cos(Lon);
        GeoFrame G;
        GeodeticToEcef(LatDeg, LonDeg, Height, G.Origin);
        const double E[3] = {-SinLon, CosLon, 0.0};
        const double N[3] = {-SinLat * CosLon, -SinLat * SinLon, CosLat};
        const double U[3] = {CosLat * CosLon, CosLat * SinLon, SinLat};
        for (int i = 0; i < 3; ++i) {
            G.East[i] = E[i];
            G.North[i] = N[i];
            G.Up[i] = U[i];
        }
        return G;
    }

    // ECEF vector (metres) to an engine vector, scaled by `Scale`.
    void VectorToEngine(const double V[3], double Scale, double Out[3]) const {
        Out[0] = Scale * Dot(East, V);
        Out[1] = -Scale * Dot(North, V);
        Out[2] = Scale * Dot(Up, V);
    }
    // Engine vector to an ECEF vector, divided by `Scale`.
    void VectorToEcef(const double V[3], double Scale, double Out[3]) const {
        for (int i = 0; i < 3; ++i) Out[i] = (V[0] * East[i] - V[1] * North[i] + V[2] * Up[i]) / Scale;
    }

    // ECEF position to engine position (centimetres from the origin).
    void PositionToEngine(const double Ecef[3], double Out[3]) const {
        const double D[3] = {Ecef[0] - Origin[0], Ecef[1] - Origin[1], Ecef[2] - Origin[2]};
        VectorToEngine(D, UnitsPerMetre, Out);
    }
    // Engine position to ECEF.
    void PositionToEcef(const double Engine[3], double Out[3]) const {
        VectorToEcef(Engine, UnitsPerMetre, Out);
        for (int i = 0; i < 3; ++i) Out[i] += Origin[i];
    }
    // ECEF offset in metres (a tile vertex relative to its centre) to engine units.
    void OffsetToEngine(const double V[3], double Out[3]) const { VectorToEngine(V, UnitsPerMetre, Out); }
    // Directions (normals, view vectors) keep their length.
    void DirectionToEngine(const double D[3], double Out[3]) const { VectorToEngine(D, 1.0, Out); }
    void DirectionToEcef(const double D[3], double Out[3]) const { VectorToEcef(D, 1.0, Out); }

private:
    static double Dot(const double A[3], const double B[3]) { return A[0] * B[0] + A[1] * B[1] + A[2] * B[2]; }
};

}  // namespace OgcCdb
