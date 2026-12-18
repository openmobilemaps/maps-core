#include "LineGeometryBuilder.h"
#include "VectorTileGeometryHandler.h"
#include "CoordinateConversionHelper.h"
#include "CoordinateSystemFactory.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {
float unpackComponent(uint32_t packed, bool offset) {
    const uint16_t bits = offset ? packed >> 16 : packed & 0xffff;
    const int value = bits >= 32768 ? int(bits) - 65536 : int(bits);
    return value * (2.0f / 32767.0f);
}

template <typename Vertex>
class CapturedLine : public LineGroup2dInterface {
public:
    std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return nullptr; }
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &) override {}
    std::vector<Vertex> vertices;
    std::vector<uint32_t> triangles;
    void setLines(const OwnedBytes &lines, const OwnedBytes &indices, const Vec3D &, bool) override {
        REQUIRE(lines.bytesPerElement == sizeof(Vertex));
        auto data = OwnedBytesHelper::toUniquePtr<Vertex>(lines);
        vertices.assign(data.first.get(), data.first.get() + data.second);
        if (indices.bytesPerElement == sizeof(uint16_t)) {
            auto indexData = OwnedBytesHelper::toUniquePtr<uint16_t>(indices);
            triangles.assign(indexData.first.get(), indexData.first.get() + indexData.second);
        } else {
            REQUIRE(indices.bytesPerElement == sizeof(uint32_t));
            auto indexData = OwnedBytesHelper::toUniquePtr<uint32_t>(indices);
            triangles.assign(indexData.first.get(), indexData.first.get() + indexData.second);
        }
    }
    void setTerrainDisplacement(bool, float) override {}
    void setTerrainDraped(bool) override {}
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return nullptr; }
};

template <typename Vertex>
void checkPackedExtrusion(double value) {
    std::vector<Vertex, ReleasableAllocator<Vertex>> attributes;
    std::vector<uint32_t, ReleasableAllocator<uint32_t>> indices;
    uint32_t count = 0;
    int32_t previous = -1, previousPrevious = -1;
    LineGeometryBuilder::pushLineVertex({1, 2, 3}, {value, -value, value}, 1, 1,
        7, 0.25, 2, false, false, count, previousPrevious, previous, attributes, indices,
        std::is_same_v<Vertex, PackedLineVertex3d>, {-value, value, -value});
    REQUIRE(attributes.size() == 1);
    for (size_t axis = 0; axis < std::size(attributes[0].packedExtrude); ++axis) {
        const double expected = axis == 1 ? -value : value;
        CHECK(unpackComponent(attributes[0].packedExtrude[axis], false) == Catch::Approx(expected).margin(0.000031));
        CHECK(unpackComponent(attributes[0].packedExtrude[axis], true) == Catch::Approx(-expected).margin(0.000031));
    }
}
}

TEST_CASE("Line offset moves caps together toward the right", "[line-offset]") {
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    auto line = std::make_shared<CapturedLine<PackedLineVertex>>();
    LineGeometryBuilder::buildLines<PackedLineVertex>(line, {{{{0, 0, 0}, {10, 0, 0}}, 0}}, {0, 0, 0}, cap, LineJoinType::MITER, false, false);
    REQUIRE_FALSE(line->vertices.empty());
    for (const auto &vertex : line->vertices) {
        CHECK(unpackComponent(vertex.packedExtrude[0], true) == 0.0f);
        CHECK(unpackComponent(vertex.packedExtrude[1], true) == Catch::Approx(1.0).margin(0.000031)); // y down: right of an eastbound line
    }
}

TEST_CASE("Closed polygon offset miters meet at the seam", "[line-offset]") {
    auto line = std::make_shared<CapturedLine<PackedLineVertex>>();
    const std::vector<Vec3D> ring{{0, 0, 0}, {10, 0, 0}, {10, 10, 0}, {0, 10, 0}, {0, 0, 0}};
    LineGeometryBuilder::buildLines<PackedLineVertex>(line, {{ring, 0}}, {0, 0, 0}, LineCapType::BUTT, LineJoinType::MITER, false, false);
    for (const auto &vertex : line->vertices) {
        CHECK(unpackComponent(vertex.packedExtrude[0], true) == Catch::Approx(vertex.position[0] == 0 ? 1.0 : -1.0).margin(0.000031));
        CHECK(unpackComponent(vertex.packedExtrude[1], true) == Catch::Approx(vertex.position[1] == 0 ? 1.0 : -1.0).margin(0.000031));
        // Positive offsets inset clockwise outer rings, negative offsets outset them.
    }
}

TEST_CASE("Sphere line offset points right in the tangent plane", "[line-offset]") {
    auto line = std::make_shared<CapturedLine<PackedLineVertex3d>>();
    LineGeometryBuilder::buildLines<PackedLineVertex3d>(line, {{{{-1, 0, 0}, {-0.99, 0, 0.1}}, 0}}, {0, 0, 0},
                                   LineCapType::ROUND, LineJoinType::MITER, true, false);
    REQUIRE_FALSE(line->vertices.empty());
    for (const auto &vertex : line->vertices) {
        CHECK(unpackComponent(vertex.packedExtrude[0], true) == Catch::Approx(0.0));
        CHECK(unpackComponent(vertex.packedExtrude[1], true) == Catch::Approx(-1.0).margin(0.000031)); // south of an eastbound equatorial line
        CHECK(unpackComponent(vertex.packedExtrude[2], true) == Catch::Approx(0.0));
    }
}

TEST_CASE("Polygon outlines normalize winding for insets and holes", "[line-offset]") {
    const bool reverse = GENERATE(false, true);
    const auto conversion = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getEpsg3857System(), true);
    const RectCoord bounds({3857, 0, 10, 0}, {3857, 10, 0, 0});
    VectorTileGeometryHandler handler(bounds, 4096, std::nullopt, conversion);
    auto geometry = std::make_shared<GeoJsonGeometry>();
    geometry->coordinates = {{{3857, 0, 0, 0}, {3857, 10, 0, 0}, {3857, 10, 10, 0}, {3857, 0, 10, 0}, {3857, 0, 0, 0}}};
    geometry->holes = {{{{3857, 2, 2, 0}, {3857, 2, 8, 0}, {3857, 8, 8, 0}, {3857, 8, 2, 0}, {3857, 2, 2, 0}}}};
    if (reverse) {
        std::reverse(geometry->coordinates[0].begin(), geometry->coordinates[0].end());
        std::reverse(geometry->holes[0][0].begin(), geometry->holes[0][0].end());
    }
    handler.triangulateGeoJsonPolygons(geometry);
    const auto &rings = handler.getLineCoordinates();
    REQUIRE(rings.size() == 2);
    CHECK(VectorTileGeometryHandler::signedTriangleArea(rings[0][0], rings[0][1], rings[0][2]) < 0);
    CHECK(VectorTileGeometryHandler::signedTriangleArea(rings[1][0], rings[1][1], rings[1][2]) > 0);
}

TEST_CASE("Offset joins stay bounded at near reversals", "[line-offset]") {
    auto line = std::make_shared<CapturedLine<PackedLineVertex>>();
    LineGeometryBuilder::buildLines<PackedLineVertex>(line, {{{{0, 0, 0}, {10, 0, 0}, {0, 0.001, 0}}, 0}}, {0, 0, 0},
                                   LineCapType::BUTT, LineJoinType::BEVEL, false, false);
    for (const auto &vertex : line->vertices) {
        CHECK(std::hypot(unpackComponent(vertex.packedExtrude[0], true), unpackComponent(vertex.packedExtrude[1], true)) <= 2.00005f);
    }
}

TEST_CASE("U-turn connector uses only the selected offset joins", "[line-offset]") {
    const float offset = GENERATE(-30.0f, 0.0f, 30.0f);
    auto line = std::make_shared<CapturedLine<PackedLineVertex>>();
    LineGeometryBuilder::buildLines<PackedLineVertex>(line, {{{{0, 0, 0}, {10, 0, 0}, {0, 0, 0}}, 0}}, {0, 0, 0},
                                   LineCapType::BUTT, LineJoinType::ROUND, false, false, offset);

    // At zero offset the connector has zero area; the two quarter fans form one tip.
    // For either offset sign, only two corner fans and one connector are emitted.
    REQUIRE(line->triangles.size() % 3 == 0);
    CHECK(line->vertices.size() == (offset == 0.0f ? 22 : 34));
}

TEST_CASE("Packed extrusion preserves both vectors without growing vertices", "[line-offset]") {
    std::vector<double> values{0.001, -0.001};
    for (int sample = -128; sample <= 128; ++sample) values.push_back(sample / 64.0);
    for (const double value : values) {
        checkPackedExtrusion<PackedLineVertex>(value);
        checkPackedExtrusion<PackedLineVertex3d>(value);
    }
}

TEST_CASE("Prefix progress fits fragment endpoints independently of dashes", "[line-gradient]") {
    const bool globe = GENERATE(false, true);
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::ROUND, LineCapType::SQUARE);
    const std::vector<Vec3D> points{{0, 0, 0}, {3, 4, 0}, {3, 4, 0}, {9, 12, 0}};
    const auto conversion = LineGeometryBuilder::progressConversion(points, 0.25, 0.75);
    CHECK(conversion.x == Catch::Approx(0.25));
    CHECK(conversion.y == Catch::Approx(0.5 / 15));
    const auto checkProgress = [&](auto vertex) {
        using Vertex = decltype(vertex);
        auto line = std::make_shared<CapturedLine<Vertex>>();
        LineGeometryBuilder::buildLines<Vertex>(line, {{points, 0}}, {0, 0, 0}, cap, LineJoinType::ROUND, globe, false);
        REQUIRE_FALSE(line->vertices.empty());
        for (const auto &lineVertex : line->vertices) {
            const float progress = conversion.x + lineVertex.lengthPrefix * conversion.y;
            const float expected = lineVertex.position[0] == 0 ? 0.25f : lineVertex.position[0] == 3 ? 0.25f + 0.5f / 3 : 0.75f;
            CHECK(progress == Catch::Approx(expected));
        }
    };
    if (globe) checkProgress(PackedLineVertex3d{});
    else checkProgress(PackedLineVertex{});
    const auto nextFragment = LineGeometryBuilder::progressConversion(points, 0.75, 1.0);
    CHECK(conversion.x + 15 * conversion.y == Catch::Approx(nextFragment.x));
    const auto degenerate = LineGeometryBuilder::progressConversion({{1, 1, 1}, {1, 1, 1}}, 0.4, 0.4);
    CHECK(degenerate.x == Catch::Approx(0.4));
    CHECK(degenerate.y == 0);
}
