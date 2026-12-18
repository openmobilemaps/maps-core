#include "CameraDepthRange.h"
#include "LogarithmicDepth.h"
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
double dot(const Vec3D &a, const Vec3D &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3D scaled(const Vec3D &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3D added(const Vec3D &a, const Vec3D &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3D normalized(const Vec3D &a) { return scaled(a, 1.0 / std::sqrt(dot(a, a))); }
std::vector<double> optics(double fov, double aspect, double offset) {
    std::vector<double> p(16, 0.0);
    p[5] = 1.0 / std::tan(fov * std::acos(-1.0) / 360.0);
    p[0] = p[5] / aspect;
    p[8] = offset;
    p[9] = -offset;
    p[11] = -1.0;
    return p;
}
} // namespace

TEST_CASE("Automatic camera depth covers visible terrain through every viewport ray", "[camera-depth]") {
    constexpr double R = CameraDepthRange::earthRadiusMeters;
    constexpr double inner = R + CameraDepthRange::minimumTerrainMeters;
    size_t checked = 0;
    for (double altitude : {-500.0, 1.7, 500.0, 4000.0, 8849.0, 10001.0, 50000.0, 400000.0, 40000000.0}) {
        for (double pitch : {-30.0, 0.0, 3.0, 45.0, 89.0}) {
            for (double fov : {20.0, 72.0, 140.0}) {
                for (double aspect : {1179.0 / 2556.0, 2.0}) {
                    for (double offset : {0.0, 0.35}) {
                        const double angle = pitch * std::acos(-1.0) / 180.0;
                        const Vec3D eye{0.0, R + altitude, 0.0};
                        const Vec3D forward{std::cos(angle), -std::sin(angle), 0.0};
                        const Vec3D up{std::sin(angle), std::cos(angle), 0.0};
                        const Vec3D right{0.0, 0.0, 1.0};
                        const auto p = optics(fov, aspect, offset);
                        const auto range = CameraDepthRange::forCamera(scaled(eye, 1.0 / R), forward, p);
                        REQUIRE(std::isfinite(range.nearMeters));
                        REQUIRE(std::isfinite(range.farMeters));
                        REQUIRE(range.farMeters > range.nearMeters);
                        for (int iy = 0; iy <= 8; ++iy)
                            for (int ix = 0; ix <= 8; ++ix) {
                                const auto direction =
                                    normalized(added(forward, added(scaled(right, (ix / 4.0 - 1.0 + p[8]) / p[0]),
                                                                    scaled(up, (iy / 4.0 - 1.0 + p[9]) / p[5]))));
                                const double b = dot(eye, direction);
                                for (double height : {-11000.0, -500.0, 0.0, 4000.0, 8849.0, 10000.0}) {
                                    const double radius = R + height;
                                    const double disc = b * b - (dot(eye, eye) - radius * radius);
                                    if (disc < 0.0)
                                        continue;
                                    // Include both intersections: an elevated mountain can be seen past the sea horizon.
                                    for (double t : {-b - std::sqrt(disc), -b + std::sqrt(disc)}) {
                                        if (t <= 0.2)
                                            continue;
                                        const double closest = std::clamp(-b, 0.0, t);
                                        const auto segmentMinimum = added(eye, scaled(direction, closest));
                                        if (dot(segmentMinimum, segmentMinimum) < inner * inner - 0.1)
                                            continue;
                                        const double depth = t * dot(direction, forward);
                                        CAPTURE(altitude, pitch, fov, aspect, offset, height, depth, range.nearMeters,
                                                range.farMeters);
                                        REQUIRE(depth >= range.nearMeters - 1e-5);
                                        REQUIRE(depth <= range.farMeters + 1e-5);
                                        for (bool metal : {false, true}) {
                                            auto gpu = p;
                                            range.applyToProjection(gpu, metal);
                                            const double ndc = (-gpu[10] * depth / R + gpu[14]) / (depth / R);
                                            REQUIRE(ndc >= (metal ? 0.0 : -1.0) - 1e-6);
                                            REQUIRE(ndc <= 1.0 + 1e-12);
                                        }
                                        ++checked;
                                    }
                                }
                            }
                    }
                }
            }
        }
    }
    REQUIRE(checked > 10000);
}

TEST_CASE("Depth bounds tighten with altitude and a downward viewport", "[camera-depth]") {
    constexpr double R = CameraDepthRange::earthRadiusMeters;
    const Vec3D eye{0.0, 1.0 + 50000.0 / R, 0.0};
    const auto p = optics(45.0, 1.0, 0.0);
    const auto down = CameraDepthRange::forCamera(eye, {0.0, -1.0, 0.0}, p);
    const auto horizon = CameraDepthRange::forCamera(eye, {1.0, 0.0, 0.0}, p);
    CHECK(down.nearMeters > 30000.0);
    CHECK(down.farMeters < 100000.0);
    CHECK(down.farMeters < horizon.farMeters / 5.0);
}

TEST_CASE("Automatic depth includes exaggerated terrain bounds", "[camera-depth]") {
    constexpr double R = CameraDepthRange::earthRadiusMeters;
    const Vec3D eye{0.0, 1.0 + 20000.0 / R, 0.0};
    const auto p = optics(45.0, 1.0, 0.0);
    const auto normal = CameraDepthRange::forCamera(eye, {0.0, -1.0, 0.0}, p);
    const auto exaggerated = CameraDepthRange::forCamera(
        eye, {0.0, -1.0, 0.0}, p,
        CameraDepthRange::minimumTerrainMeters * 1.5,
        CameraDepthRange::maximumTerrainMeters * 1.5);

    CHECK(exaggerated.nearMeters < normal.nearMeters);
    CHECK(exaggerated.nearMeters <= 5000.0);
}

TEST_CASE("Float depth coefficients preserve the intended near and far boundaries", "[camera-depth]") {
    for (double near : {0.1, 1.0, 1000.0, 100000.0})
        for (double ratio : {2.0, 100.0, 100000.0, 10000000.0, 100000000.0}) {
            const CameraDepthRange range{near, near * ratio};
            for (bool metal : {false, true}) {
                auto p = optics(72.0, 1.0, 0.25);
                range.applyToProjection(p, metal);
                for (double d : {range.nearMeters, range.farMeters}) {
                    CAPTURE(near, ratio, metal, d);
                    const double depth = d / CameraDepthRange::earthRadiusMeters;
                    const double ndc = (-p[10] * depth + p[14]) / depth;
                    CHECK(ndc >= (metal ? 0.0 : -1.0) - 1e-12);
                    CHECK(ndc <= 1.0 + 1e-12);
                }
                CHECK(p[8] == 0.25);
                CHECK(p[9] == -0.25);
            }
        }
}

TEST_CASE("Automatic depth preserves non-perspective custom projections", "[camera-depth]") {
    const CameraDepthRange range{30000.0, 100000.0};
    for (bool metal : {false, true}) {
        // Orthographic projection with translated x/y and caller-defined depth.
        std::vector<double> p{2.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0, 0.0,
                              0.0, 0.0, -0.5, 0.0, 0.25, -0.25, -1.5, 1.0};
        const auto original = p;
        CHECK_FALSE(range.applyToProjection(p, metal));
        CHECK(p == original);
        // General projective transforms may have a different homogeneous divisor.
        for (size_t index : {3, 7, 11, 15}) {
            p = optics(72.0, 1.0, 0.25);
            p[index] += 0.25;
            const auto custom = p;
            CHECK_FALSE(range.applyToProjection(p, metal));
            CHECK(p == custom);
        }
    }
}

TEST_CASE("Logarithmic depth assigns equal precision to equal distance ratios", "[camera-depth]") {
    const LogarithmicDepthSettings settings(true, 1.0, 10000.0);
    CHECK(LogarithmicDepth::normalized(settings, 1.0) == Catch::Approx(0.0));
    CHECK(LogarithmicDepth::normalized(settings, 10.0) == Catch::Approx(0.25));
    CHECK(LogarithmicDepth::normalized(settings, 100.0) == Catch::Approx(0.5));
    CHECK(LogarithmicDepth::normalized(settings, 1000.0) == Catch::Approx(0.75));
    CHECK(LogarithmicDepth::normalized(settings, 10000.0) == Catch::Approx(1.0));
    CHECK(LogarithmicDepth::normalized(settings, 0.1) == Catch::Approx(0.0));
    CHECK(LogarithmicDepth::normalized(settings, 100000.0) == Catch::Approx(1.0));
}

TEST_CASE("Logarithmic depth tolerance gives layer order to nearby fragments", "[camera-depth]") {
    const LogarithmicDepthSettings settings(true, 1.0, 10000.0);
    const double storedDepth = LogarithmicDepth::normalized(settings, 100.0);

    CHECK(LogarithmicDepth::normalizedWithTolerance(settings, 110.0, 10.0) == Catch::Approx(storedDepth));
    CHECK(LogarithmicDepth::normalizedWithTolerance(settings, 120.0, 10.0) > storedDepth);
    CHECK(LogarithmicDepth::normalizedWithTolerance(settings, 90.0, 10.0) < storedDepth);
    CHECK(LogarithmicDepth::normalizedWithTolerance(settings, 110.0, -10.0) ==
          Catch::Approx(LogarithmicDepth::normalized(settings, 110.0)));
}
