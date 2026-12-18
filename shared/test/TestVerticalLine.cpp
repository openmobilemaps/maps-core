#include "LineGeometryBuilder.h"
#include "LineVectorLayerDescription.h"
#include "TileGeometryCache.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "VerticalLineTileMask.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {
template <typename V> Vec3D extrusion(const V &v, bool offset = false) {
    return {LineGeometryBuilder::unpackExtrude(v.packedExtrude[0], offset),
            LineGeometryBuilder::unpackExtrude(v.packedExtrude[1], offset),
            LineGeometryBuilder::unpackExtrude(v.packedExtrude[2], offset)};
}
}

TEST_CASE("Vertical ribbon follows local up at every station without miter height spikes", "[line][vertical]") {
    const Vec3D origin{1, 0, 0};
    // A bend, reversal and repeated position, all near the equator.
    const std::vector<Vec3D> points{{0, 0, 0}, {0, 0.01, 0}, {0, 0.01, 0}, {0, 0.01, 0.01}, {0, 0.01, 0}};
    const auto mesh = LineGeometryBuilder::buildVerticalMesh<PackedLineVertex3d>(
        {{points, 3}}, origin, LineCapType::BUTT, false);
    REQUIRE(mesh.vertices.size() == 8);
    REQUIRE(mesh.indices.size() == 18);
    for (const auto &v : mesh.vertices) {
        const auto up = Vec3DHelper::normalize(Vec3D(v.position[0], v.position[1], v.position[2]) + origin);
        const auto e = extrusion(v);
        CHECK(Vec3DHelper::length(Vec3DHelper::crossProduct(up, e)) < 0.0001);
        CHECK(Vec3DHelper::length(e) == Catch::Approx(1).margin(0.0001));
        CHECK(Vec3DHelper::dotProduct(up, extrusion(v, true)) == Catch::Approx(0).margin(0.0001));
        CHECK(std::round(v.styling / 100) == 3);
        CHECK(v.lengthPrefix >= 0);
    }
    const auto compact = LineGeometryBuilder::buildVerticalMesh<SimpleLineVertex3d>(
        {{points, 3}}, origin, LineCapType::BUTT, false);
    CHECK(compact.vertices.size() == mesh.vertices.size());
    CHECK(compact.indices == mesh.indices);
}

TEST_CASE("Vertical caps keep their extension and along-line styling metrics", "[line][vertical]") {
    const auto cap = GENERATE(LineCapType::BUTT, LineCapType::SQUARE, LineCapType::ROUND);
    const bool dotted = GENERATE(false, true);
    const std::vector<Vec3D> points{{0, 0, 0}, {0, 0, 0.02}};
    const auto mesh = LineGeometryBuilder::buildVerticalMesh<PackedLineVertex3d>(
        {{points, 0}}, {1, 0, 0}, cap, dotted);
    REQUIRE_FALSE(mesh.indices.empty());
    bool extended = false;
    for (const auto &v : mesh.vertices) {
        REQUIRE(std::isfinite(Vec3DHelper::length(extrusion(v))));
        CHECK(v.lengthPrefix == Catch::Approx(v.position[2]).margin(0.00001));
        if (std::abs(v.lengthCorrection) > 0.1) extended = true;
    }
    CHECK(extended == (cap != LineCapType::BUTT || dotted));
}

TEST_CASE("Vertical geometry never aliases horizontal cache entries", "[line][vertical]") {
    TileGeometryCache::Key flat{TileGeometryCache::Kind::Line};
    auto vertical = flat;
    vertical.lineVertical = true;
    CHECK((flat < vertical || vertical < flat));
}

TEST_CASE("Vertical tile masks give buffered segments and shared edges one owner", "[line][vertical]") {
    const RectCoord west({3857, -10, 10, 0}, {3857, 0, 0, 0});
    const RectCoord east({3857, 0, 10, 0}, {3857, 10, 0, 0});
    std::vector<Vec2D> westLine{{-5, 2}, {5, 8}};
    auto eastLine = westLine;
    const auto westMask = splitVerticalLineAtTileEdges(westLine, west);
    const auto eastMask = splitVerticalLineAtTileEdges(eastLine, east);
    REQUIRE(westLine == eastLine);
    REQUIRE(westLine.size() == 3);
    CHECK(westLine[1] == Vec2D(0, 5));
    CHECK(westMask == std::vector<bool>{true, false});
    CHECK(eastMask == std::vector<bool>{false, true});

    westLine = eastLine = {{0, 2}, {0, 8}};
    CHECK(splitVerticalLineAtTileEdges(westLine, west) == std::vector<bool>{false});
    CHECK(splitVerticalLineAtTileEdges(eastLine, east) == std::vector<bool>{true});

    // Each tile keeps the original round cap at its end, but neither makes
    // a new cap at the cut. Together their indices partition the full ribbon.
    const std::vector<std::tuple<std::vector<Vec3D>, int>> line{{{{0, 0, 0}, {0, 0, 0.01}, {0, 0, 0.02}}, 0}};
    const std::vector<std::vector<bool>> westOwnership{westMask}, eastOwnership{eastMask};
    const auto full = LineGeometryBuilder::buildVerticalMesh<PackedLineVertex3d>(line, {1, 0, 0}, LineCapType::ROUND, false);
    const auto left = LineGeometryBuilder::buildVerticalMesh<PackedLineVertex3d>(line, {1, 0, 0}, LineCapType::ROUND, false, &westOwnership);
    const auto right = LineGeometryBuilder::buildVerticalMesh<PackedLineVertex3d>(line, {1, 0, 0}, LineCapType::ROUND, false, &eastOwnership);
    REQUIRE_FALSE(left.indices.empty());
    REQUIRE_FALSE(right.indices.empty());
    auto combined = left.indices;
    combined.insert(combined.end(), right.indices.begin(), right.indices.end());
    CHECK(combined == full.indices);
}

TEST_CASE("Vertical layout and dimensionless anchor parse and survive cloning", "[line][vertical]") {
    const std::string json = R"({"version":8,"sources":{"s":{"type":"vector","tiles":["https://example.com/{z}/{x}/{y}"]}},
      "layers":[{"id":"border","type":"line","source":"s","source-layer":"boundaries",
        "maxzoom":30,"layout":{"line-vertical":true,"line-cap":"butt"},
        "paint":{"line-vertical-fade":1,"line-anchor":["interpolate",["linear"],["zoom"],0,-1,10,1.7],"line-width":12}},
        {"id":"default","type":"line","source":"s","source-layer":"boundaries"}]})";
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", json, nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    const auto line = std::dynamic_pointer_cast<LineVectorLayerDescription>(parsed.mapDescription->layers[0]);
    REQUIRE(line);
    REQUIRE(line->style.lineVertical);
    CHECK(line->maxZoom == 30);
    CHECK(line->style.getLineCap(EvaluationContext(26, 1, std::make_shared<FeatureContext>(), nullptr)) == LineCapType::BUTT);
    CHECK_FALSE(line->style.isSimpleLine());
    CHECK(line->style.getUsedKeys().containsUsedKey(ValueKeys::ZOOM));
    const auto feature = std::make_shared<FeatureContext>();
    CHECK(line->style.getLineAnchor(EvaluationContext(0, 3, feature, nullptr)) == -1);
    CHECK(line->style.getLineAnchor(EvaluationContext(10, 3, feature, nullptr)) == Catch::Approx(1.7));
    const auto clone = line->clone();
    const auto copied = dynamic_cast<LineVectorLayerDescription *>(clone.get());
    REQUIRE(copied);
    CHECK(copied->style.lineVertical);
    CHECK(copied->style.getLineVerticalFade(EvaluationContext(26, 1, feature, nullptr)) == 1);
    CHECK(copied->style.getLineAnchor(EvaluationContext(10, 2, feature, nullptr)) == Catch::Approx(1.7));
    const auto flat = std::dynamic_pointer_cast<LineVectorLayerDescription>(parsed.mapDescription->layers[1]);
    CHECK_FALSE(flat->style.lineVertical);
    CHECK(flat->style.getLineVerticalFade(EvaluationContext(26, 1, feature, nullptr)) == 0);
    CHECK(flat->style.getLineAnchor(EvaluationContext(0, 1, feature, nullptr)) == 0);
    CHECK(flat->style.isSimpleLine());
}
