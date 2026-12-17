#include "TerrainMeshInterface.h"
#include "Tiled2dMapElevationProvider.h"
#include "TerrainMeshBatch.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
using Vertex = std::array<float, 12>;

Vertex vertex(float longitude, float colatitude, float u, float v, float skirt = 0) {
    Vertex result{};
    result[0] = std::sin(double(colatitude)) * std::cos(double(longitude));
    result[1] = std::cos(double(colatitude));
    result[2] = -std::sin(double(longitude)) * std::sin(double(colatitude));
    result[4] = longitude; result[5] = colatitude;
    result[6] = u; result[7] = v; result[8] = skirt;
    return result;
}

template<size_t V, size_t I>
std::shared_ptr<TerrainMeshInterface> mesh(const std::array<Vertex, V> &vertices,
                                            const std::array<uint16_t, I> &indices, bool mercator = false) {
    return TerrainMeshInterface::create(djinni::DataRef(vertices.data(), sizeof(vertices)),
        djinni::DataRef(indices.data(), sizeof(indices)), Vec3D(0, 0, 0), mercator, 256, 32);
}

std::vector<Vertex> controlPoints(const std::shared_ptr<TerrainMeshInterface> &mesh) {
    const auto bytes = mesh->getVertices();
    REQUIRE(bytes.len() % sizeof(Vertex) == 0);
    std::vector<Vertex> result(bytes.len() / sizeof(Vertex));
    std::memcpy(result.data(), bytes.buf(), bytes.len());
    return result;
}

std::vector<Vertex> longitudinalEdge(const std::vector<Vertex> &vertices,
                                     const Vertex &a, const Vertex &b, float skirt) {
    const auto uvCoordinate = [&](const Vertex &v) { return a[6] != b[6] ? v[6] : v[7]; };
    const auto onEdge = [&](const Vertex &v) {
        if (a[6] == b[6]) return v[6] == a[6];
        if (a[7] == b[7]) return v[7] == a[7];
        return v[6] == v[7]; // The oblique fixture runs from UV (0, 0) to (1, 1).
    };
    std::vector<Vertex> result;
    for (const auto &v : vertices) if (onEdge(v) && v[8] == skirt) result.push_back(v);
    std::sort(result.begin(), result.end(), [&](const Vertex &x, const Vertex &y) {
        return uvCoordinate(x) < uvCoordinate(y);
    });
    result.erase(std::unique(result.begin(), result.end(), [&](const Vertex &x, const Vertex &y) {
        return uvCoordinate(x) == uvCoordinate(y);
    }), result.end());
    return result;
}

std::vector<std::array<float, 8>> softwareTopEdge(const std::shared_ptr<TerrainMeshInterface> &mesh,
                                                   const Vertex &a, const Vertex &b) {
    const bool vertical = a[6] == b[6], horizontal = a[7] == b[7];
    const auto coordinate = [vertical](const std::array<float, 8> &v) { return v[vertical ? 5 : 4]; };
    std::vector<std::array<float, 8>> result;
    for (const auto &batch : mesh->getSoftwareBatches()) {
        REQUIRE(batch.vertices.len() % (8 * sizeof(float)) == 0);
        for (size_t i = 0; i < batch.vertices.len(); i += 8 * sizeof(float)) {
            std::array<float, 8> v{};
            std::memcpy(v.data(), batch.vertices.buf() + i, sizeof(v));
            const bool onEdge = vertical ? v[4] == a[6] : horizontal ? v[5] == a[7] : v[4] == v[5];
            const float radius = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (onEdge && radius > .99999f) result.push_back(v);
        }
    }
    std::sort(result.begin(), result.end(), [&](const auto &x, const auto &y) { return coordinate(x) < coordinate(y); });
    for (size_t i = 1; i < result.size(); ++i) if (coordinate(result[i - 1]) == coordinate(result[i]))
        CHECK(std::memcmp(result[i - 1].data(), result[i].data(), sizeof(result[i])) == 0);
    result.erase(std::unique(result.begin(), result.end(), [&](const auto &x, const auto &y) {
        return coordinate(x) == coordinate(y);
    }), result.end());
    return result;
}

float signedSkirtArea(const Vertex &a, const Vertex &b, const Vertex &c, bool vertical) {
    const auto longitudinal = [vertical](const Vertex &v) { return v[vertical ? 7 : 6]; };
    return (longitudinal(b) - longitudinal(a)) * (c[8] - a[8]) -
           (b[8] - a[8]) * (longitudinal(c) - longitudinal(a));
}

void checkStrip(const Vertex &topA, const Vertex &topB, const Vertex &interior, bool mercator) {
    constexpr float skirt = .001f;
    auto bottomA = topA, bottomB = topB;
    bottomA[8] = bottomB[8] = skirt;
    const auto strip = mesh(std::array<Vertex, 4>{topA, topB, bottomB, bottomA},
                            std::array<uint16_t, 6>{0, 1, 2, 0, 2, 3}, mercator);
    const auto points = controlPoints(strip);
    REQUIRE(points.size() == 16 * 3); // Two patches per longitudinal segment instead of 128.

    const auto factors = strip->getFactors();
    REQUIRE(factors.len() == 16 * 6 * sizeof(float));
    std::array<float, 16 * 6> caps{};
    std::memcpy(caps.data(), factors.buf(), factors.len());
    const bool vertical = topA[6] == topB[6];
    const auto sourceArea = signedSkirtArea(topA, topB, bottomB, vertical);
    REQUIRE(sourceArea != 0);
    for (size_t i = 0; i < 16; ++i) {
        CHECK(std::count(caps.begin() + i * 6, caps.begin() + i * 6 + 3, 2.f) == 1);
        CHECK(caps[i * 6 + 4] == 2.f);
        CHECK(caps[i * 6 + 5] == 2.f);
        CHECK(signedSkirtArea(points[i * 3], points[i * 3 + 1], points[i * 3 + 2], vertical) * sourceArea > 0);
    }

    const auto surface = mesh(std::array<Vertex, 3>{topA, topB, interior},
                              std::array<uint16_t, 3>{0, 1, 2}, mercator);
    const auto surfaceEdge = longitudinalEdge(controlPoints(surface), topA, topB, 0);
    const auto stripTop = longitudinalEdge(points, topA, topB, 0);
    const auto stripBottom = longitudinalEdge(points, topA, topB, skirt);
    REQUIRE(surfaceEdge.size() == 9);
    REQUIRE(stripTop.size() == surfaceEdge.size());
    REQUIRE(stripBottom.size() == surfaceEdge.size());
    for (size_t i = 0; i < surfaceEdge.size(); ++i) {
        CHECK(std::memcmp(surfaceEdge[i].data(), stripTop[i].data(), sizeof(Vertex)) == 0);
        for (size_t j = 0; j < 8; ++j)
            CHECK(std::memcmp(&stripTop[i][j], &stripBottom[i][j], sizeof(float)) == 0);
    }
    const auto softwareSurface = softwareTopEdge(surface, topA, topB);
    const auto softwareStrip = softwareTopEdge(strip, topA, topB);
    REQUIRE(softwareSurface.size() == 257); // Eight CPU segments, each tessellated into 32 GPU fallback steps.
    REQUIRE(softwareStrip.size() == softwareSurface.size());
    for (size_t i = 0; i < softwareSurface.size(); ++i)
        CHECK(std::memcmp(softwareSurface[i].data(), softwareStrip[i].data(), sizeof(softwareSurface[i])) == 0);
}
}

TEST_CASE("Terrain field culling bounds use decoded extrema including negative elevations", "[terrain-mesh]") {
    const std::array<uint8_t, 8> pixels{0, 255, 0, 255, 255, 0, 255, 255};
    const CpuElevationGrid grid(djinni::DataRef(pixels.data(), pixels.size()), 2, 1,
                                Vec3D(.1f, -.2f, .3f), -.4f);
    CHECK(grid.measuredAbsoluteHeightBound() == Catch::Approx(.8));
    CHECK(grid.measuredAbsoluteHeightBound() < grid.absoluteHeightBound());
    for (double u : {0., .25, .5, .75, 1.})
        CHECK(std::abs(grid.sample(u, 0)) <= grid.measuredAbsoluteHeightBound());
    CHECK(CpuElevationGrid({-.03f, .02f}, 2, 1).measuredAbsoluteHeightBound() == Catch::Approx(.03));
    CHECK(std::isinf(CpuElevationGrid({std::numeric_limits<float>::quiet_NaN()}, 1, 1).measuredAbsoluteHeightBound()));
}

TEST_CASE("Terrain skirt pairs use longitudinal patches with unchanged surface seams", "[terrain-mesh]") {
    SECTION("Non-Mercator horizontal edge") {
        checkStrip(vertex(.1f, 1.2f, 0, 0), vertex(.3f, 1.2f, 1, 0),
                   vertex(.2f, 1.1f, .5f, 1), false);
    }
    SECTION("Mercator oblique edge") {
        checkStrip(vertex(.1f, -1.2f, 0, 0), vertex(.3f, -1.3f, 1, 1),
                   vertex(.2f, -1.1f, .5f, 0), true);
    }
    SECTION("Mercator vertical edge") {
        checkStrip(vertex(.1f, -1.1f, 0, 0), vertex(.1f, -1.3f, 0, 1),
                   vertex(.2f, -1.2f, 1, .5f), true);
    }
    SECTION("Reversed horizontal edge") {
        checkStrip(vertex(.3f, 1.2f, 1, 0), vertex(.1f, 1.2f, 0, 0),
                   vertex(.2f, 1.1f, .5f, 1), false);
    }
}

TEST_CASE("Unpaired and mismatched terrain skirt triangles retain full subdivision", "[terrain-mesh]") {
    const auto topA = vertex(.1f, 1.2f, 0, 0);
    const auto topB = vertex(.3f, 1.2f, 1, 0);
    auto bottomA = topA, bottomB = topB;
    bottomA[8] = bottomB[8] = .001f;
    const std::array<Vertex, 4> corners{topA, topB, bottomB, bottomA};
    CHECK(controlPoints(mesh(corners, std::array<uint16_t, 3>{0, 1, 2})).size() == 64 * 3);

    bottomA[8] = .002f;
    CHECK(controlPoints(mesh(std::array<Vertex, 4>{topA, topB, bottomB, bottomA},
                             std::array<uint16_t, 6>{0, 1, 2, 0, 2, 3})).size() == 128 * 3);
}
