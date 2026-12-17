#include "Tiled2dMapVectorSourceVectorTileDataManager.h"
#include "Tiled2dMapVectorPolygonTile.h"
#include "Tiled2dMapVectorPolygonPatternTile.h"
#include "MapScene.h"
#include "CoordinateSystemFactory.h"
#include "helper/CameraTestRenderingContext.h"
#include "PolygonExtrusionGeometry.h"
#include "Vec2DHelper.h"
#include <catch2/catch_approx.hpp>
#include "Tiled2dMapVectorPolygonExtrusionTile.h"
#include "helper/TestScheduler.h"
#include "PolygonExtrusionVectorLayerDescription.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "earcut.hpp"
#include <array>
#include <set>
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Fill extrusion parses feature heights and reevaluates state", "[fill-extrusion]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("extrusion", R"({
      "version": 8,
      "sources": {"buildings": {"type":"vector", "tiles":["https://example.test/{z}/{x}/{y}.pbf"]}},
      "layers": [{"id":"buildings", "type":"fill-extrusion", "source":"buildings", "source-layer":"building",
        "paint":{"fill-extrusion-height":["coalesce",["feature-state","height"],["get","height"]],
                 "fill-extrusion-base":["get","base"], "fill-extrusion-color":"#ff0000"}}]
    })", nullptr, {}, strings, {});
    REQUIRE(result.mapDescription);
    REQUIRE(result.mapDescription->layers.size() == 1);
    auto layer = std::dynamic_pointer_cast<PolygonExtrusionVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer);
    CHECK(layer->getType() == VectorLayerType::polygonExtrusion);
    CHECK_FALSE(layer->selfMasked);
    CHECK(layer->getUsedKeys().containsUsedKey(strings->add("height")));
    CHECK(layer->getUsedKeys().isStateDependant());
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POLYGON,
        FeatureContext::mapType{{strings->add("height"), 40.0}, {strings->add("base"), 10.0}}, 42);
    auto state = std::make_shared<Tiled2dMapVectorStateManager>(*strings);
    const EvaluationContext context(15, 1, feature, state);
    CHECK(layer->style.getExtrusionHeights(context) == std::pair(40.0, 10.0));
    state->setFeatureState("42", {{"height", VectorLayerFeatureInfoValue({}, 80.0, {}, {}, {}, {}, {})}});
    CHECK(layer->style.getExtrusionHeights(context) == std::pair(80.0, 10.0));
    auto cloned = layer->clone();
    CHECK(static_cast<PolygonExtrusionVectorLayerDescription &>(*cloned).style.getExtrusionHeights(context) == std::pair(80.0, 10.0));
    state->setFeatureState("42", {{"height", VectorLayerFeatureInfoValue({}, -1.0, {}, {}, {}, {}, {})}});
    CHECK(layer->style.getExtrusionHeights(context) == std::pair(0.0, 0.0));
}

TEST_CASE("Extrusion walls include courtyard edges but exclude roof diagonals", "[fill-extrusion]") {
    using Point = std::array<double, 2>;
    const std::vector<std::vector<Point>> rings{
        {{0,0}, {10,0}, {10,10}, {0,10}},
        {{3,3}, {3,7}, {7,7}, {7,3}}
    };
    const auto indices = mapbox::earcut<uint16_t>(rings);
    const std::vector<Vec2D> vertices{{0,0},{10,0},{10,10},{0,10},{3,3},{3,7},{7,7},{7,3}};
    auto mesh = PolygonExtrusionGeometry::build(vertices, indices, RectD(-1,-1,12,12), 0);
    int walls = 0;
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        bool wall = false;
        for (int j = 0; j < 3; ++j) wall |= mesh.vertices[mesh.indices[i+j]].level == 0;
        if (wall) ++walls;
    }
    CHECK(walls == 16); // Outer and courtyard edges, never roof diagonals.
    CHECK_THROWS_AS(PolygonExtrusionGeometry::build(vertices, {0,1,99}, RectD(0,0,10,10), 0), std::invalid_argument);
}

TEST_CASE("Extrusions clip tile buffers without adding walls on tile cuts", "[fill-extrusion]") {
    const std::vector<Vec2D> vertices{{-1,1},{3,1},{3,3},{-1,3}};
    const std::vector<uint16_t> indices{0,1,2,0,2,3};
    const auto mesh = PolygonExtrusionGeometry::build(vertices, indices, RectD(0,0,2,4), 0, 0.5);
    REQUIRE_FALSE(mesh.indices.empty());
    bool interpolatedWall = false;
    for (auto &v : mesh.vertices) {
        CHECK(v.position.x >= 0); CHECK(v.position.x <= 2);
        interpolatedWall |= v.level > 0 && v.level < 1;
    }
    CHECK(interpolatedWall);
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        auto a = mesh.vertices[mesh.indices[i]], b = mesh.vertices[mesh.indices[i+1]], c = mesh.vertices[mesh.indices[i+2]];
        if (a.level < 1 || b.level < 1 || c.level < 1) {
            CHECK(a.position.y == b.position.y);
            CHECK(a.position.y == c.position.y);
        }
    }
}

TEST_CASE("Extrusion paint controls preserve defaults and scale both heights", "[fill-extrusion]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("extrusion", R"({
      "version":8,"sources":{"buildings":{"type":"geojson","data":{"type":"FeatureCollection","features":[]}}},
      "layers":[{"id":"buildings","source":"buildings","type":"fill-extrusion",
        "layout":{"fill-extrusion-edge-radius":1},
        "paint":{"fill-extrusion-height":40,"fill-extrusion-base":10,
          "fill-extrusion-vertical-scale":["coalesce",["global-state","scale"],1],
          "fill-extrusion-rounded-roof":false,"fill-extrusion-vertical-gradient":false,
          "fill-extrusion-height-alignment":"terrain","fill-extrusion-base-alignment":"flat"}}]
    })", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    auto layer = std::dynamic_pointer_cast<PolygonExtrusionVectorLayerDescription>(parsed.mapDescription->layers[0]);
    auto state = std::make_shared<Tiled2dMapVectorStateManager>(*strings);
    const EvaluationContext context(15, 1, std::make_shared<FeatureContext>(), state);
    CHECK(layer->style.getExtrusionRadius(context) == 1);
    CHECK_FALSE(layer->style.extrusionRoundedRoofEvaluator.getResult(context, true).value);
    CHECK_FALSE(layer->style.extrusionGradientEvaluator.getResult(context, true).value);
    CHECK(layer->style.extrusionHeightAlignmentEvaluator.getResult(context, std::string("flat")).value == "terrain");
    CHECK(layer->style.extrusionBaseAlignmentEvaluator.getResult(context, std::string("terrain")).value == "flat");
    CHECK(layer->style.getExtrusionHeights(context) == std::pair(40.0, 10.0));
    state->setGlobalState({{"scale", VectorLayerFeatureInfoValue({}, 0.5, {}, {}, {}, {}, {})}});
    CHECK(layer->style.getExtrusionHeights(context) == std::pair(20.0, 5.0));
    auto clone = layer->clone();
    CHECK(static_cast<PolygonExtrusionVectorLayerDescription &>(*clone).style.getExtrusionHeights(context) == std::pair(20.0, 5.0));
    state->setGlobalState({{"scale", VectorLayerFeatureInfoValue({}, -1.0, {}, {}, {}, {}, {})}});
    CHECK(layer->style.getExtrusionHeights(context) == std::pair(0.0, 0.0));
}

TEST_CASE("Rounded extrusion mesh retains holes and has no wall across tile cuts", "[fill-extrusion]") {
    const std::vector<std::vector<std::array<double, 2>>> rings{
        {{0,0}, {20,0}, {20,20}, {0,20}}, {{6,6}, {6,14}, {14,14}, {14,6}}
    };
    std::vector<Vec2D> vertices;
    for (auto &ring : rings) for (auto p : ring) vertices.emplace_back(p[0], p[1]);
    const auto triangles = mapbox::earcut<uint16_t>(rings);
    const auto sharp = PolygonExtrusionGeometry::build(vertices, triangles, RectD(-1,-1,22,22), 0);
    const auto rounded = PolygonExtrusionGeometry::build(vertices, triangles, RectD(-1,-1,22,22), 1);
    REQUIRE(rounded.vertices.size() > sharp.vertices.size());
    REQUIRE_FALSE(rounded.indices.empty());
    bool bevel = false, courtyard = false;
    for (auto &v : rounded.vertices) {
        CHECK(std::isfinite(v.position.x));
        CHECK(std::isfinite(v.position.y));
        CHECK(v.drop >= 0);
        CHECK(v.drop <= 1);
        bevel |= v.normalUp > 0 && v.normalUp < 0.99;
        courtyard |= v.position.x >= 5 && v.position.x <= 15 && v.position.y >= 5 && v.position.y <= 15 && v.level == 0;
    }
    CHECK(bevel);
    CHECK(courtyard);
    for (auto index : rounded.indices) CHECK(index < rounded.vertices.size());
    auto clipped = PolygonExtrusionGeometry::build(vertices, triangles, RectD(10,-1,11,22), 1);
    for (auto &v : clipped.vertices) CHECK(v.position.x >= 10);
    for (size_t i = 0; i < clipped.indices.size(); i += 3) {
        const auto &a = clipped.vertices[clipped.indices[i]], &b = clipped.vertices[clipped.indices[i+1]], &c = clipped.vertices[clipped.indices[i+2]];
        CHECK_FALSE((a.position.x == 10 && b.position.x == 10 && c.position.x == 10 && (a.level == 0 || b.level == 0 || c.level == 0)));
    }
    CHECK_THROWS_AS(PolygonExtrusionGeometry::build(vertices, {0,1,99}, RectD(0,0,20,20), 1), std::invalid_argument);
}

TEST_CASE("Rounded extrusion tile cuts have matching bevel endpoints", "[fill-extrusion]") {
    std::vector<Vec2D> points{{0,0},{20,0},{20,20},{0,20}};
    std::vector<uint16_t> triangles{0,1,2,0,2,3};
    auto left = PolygonExtrusionGeometry::build(points, triangles, RectD(-1,-1,11,22), 1);
    auto right = PolygonExtrusionGeometry::build(points, triangles, RectD(10,-1,11,22), 1);
    auto endpoints = [](const auto &mesh) {
        std::set<std::array<double, 5>> values;
        for (auto &v : mesh.vertices) if (v.position.x == 10)
            values.insert({v.position.y, v.inset.x, v.inset.y, v.drop, v.level});
        return values;
    };
    REQUIRE_FALSE(endpoints(left).empty());
    CHECK(endpoints(left) == endpoints(right));
}

TEST_CASE("Extrusion layer replacement rebuilds only when layout changes", "[fill-extrusion]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto parse = [&](const std::string &layout, const std::string &color = "#ff0000") {
        const auto json = R"({"version":8,"sources":{"buildings":{"type":"geojson","data":{"type":"FeatureCollection","features":[]}}},
            "layers":[{"id":"buildings","source":"buildings","type":"fill-extrusion","layout":)" + layout +
            R"(,"paint":{"fill-extrusion-height":40,"fill-extrusion-color":")" + color + R"("}}]})";
        auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("extrusion", json, nullptr, {}, strings, {});
        REQUIRE(parsed.mapDescription);
        return std::dynamic_pointer_cast<PolygonExtrusionVectorLayerDescription>(parsed.mapDescription->layers.at(0));
    };
    class Tile : public Tiled2dMapVectorPolygonExtrusionTile {
    public:
        using Tiled2dMapVectorPolygonExtrusionTile::Tiled2dMapVectorPolygonExtrusionTile;
        int rebuilds = 0, updates = 0;
        void setVectorTileData(const Tiled2dMapVectorTileDataVector &) override { ++rebuilds; }
        bool update() override { ++updates; return true; }
    };
    class Callback final : public ActorObject, public Tiled2dMapVectorLayerTileCallbackInterface {
    public:
        void tileIsReady(const Tiled2dMapVersionedTileInfo &, const std::string &, const WeakActor<Tiled2dMapVectorTile> &) override {}
        void tileIsInteractable(const std::string &) override {}
    };
    const auto layout = R"({"fill-extrusion-edge-radius":["get","radius"]})";
    auto scheduler = std::make_shared<TestScheduler>();
    Actor<Callback> callback(std::make_shared<Mailbox>(scheduler));
    auto tile = std::make_shared<Tile>(std::weak_ptr<MapInterface>{}, std::weak_ptr<Tiled2dMapVectorLayer>{},
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(RectCoord(Coord(4326, 0, 1, 0), Coord(4326, 1, 0, 0)), 0, 0, 0, 15, 15), 0),
        WeakActor<Tiled2dMapVectorLayerTileCallbackInterface>(callback.unsafe()->mailbox, callback.unsafe()),
        parse(layout), nullptr, std::make_shared<Tiled2dMapVectorStateManager>(*strings));
    tile->mailbox = std::make_shared<Mailbox>(scheduler);
    // Exercise the real replacement branch without creating GPU resources.
    auto replace = [&](const std::shared_ptr<PolygonExtrusionVectorLayerDescription> &description, int rebuilds, int updates) {
        tile->updateVectorLayerDescription(description, {});
        scheduler->drain();
        CHECK(tile->rebuilds == rebuilds);
        CHECK(tile->updates == updates);
    };
    auto recolored = parse(layout, "#00ff00");
    replace(recolored, 0, 1); // Equal expressions have different object identities.
    auto raised = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(std::shared_ptr<VectorLayerDescription>(recolored->clone()));
    raised->style.extrusionHeightEvaluator.updateValue(std::make_shared<StaticValue>(80.0));
    replace(raised, 0, 2);
    replace(parse(R"({"fill-extrusion-edge-radius":0.5})"), 1, 2);
    replace(parse("{}"), 2, 2);
    replace(parse("{}", "#0000ff"), 2, 3);
    replace(parse(R"({"fill-extrusion-edge-radius":1})"), 3, 3);
    auto wall = parse("{}");
    wall->style.extrusionLineWidthEvaluator.updateValue(std::make_shared<StaticValue>(2.0));
    replace(wall, 4, 3);
    auto patterned = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(std::shared_ptr<VectorLayerDescription>(wall->clone()));
    patterned->style.extrusionPatternEvaluator.updateValue(std::make_shared<StaticValue>(std::string("brick")));
    replace(patterned, 5, 3);
    auto otherPattern = std::static_pointer_cast<PolygonExtrusionVectorLayerDescription>(std::shared_ptr<VectorLayerDescription>(patterned->clone()));
    otherPattern->style.extrusionPatternEvaluator.updateValue(std::make_shared<StaticValue>(std::string("windows")));
    replace(otherPattern, 5, 4);
    replace(wall, 6, 4);

}

TEST_CASE("Extrusion vector helpers preserve zero normals and perpendicular orientation", "[fill-extrusion]") {
    const auto zero = Vec2DHelper::normalizeOrZero(Vec2D(0, 0));
    CHECK(zero.x == 0);
    CHECK(zero.y == 0);
    const auto normal = Vec2DHelper::normalizeOrZero(Vec2D(3, 4));
    CHECK(normal.x == Catch::Approx(0.6));
    CHECK(normal.y == Catch::Approx(0.8));
    const auto perpendicular = Vec2DHelper::perpendicular(Vec2D(3, 4));
    CHECK(perpendicular.x == -4);
    CHECK(perpendicular.y == 3);
}

TEST_CASE("Fill, pattern and extrusion dispatch to distinct tiles", "[fill-extrusion]") {
    class Manager final : public Tiled2dMapVectorSourceVectorTileDataManager {
    public:
        using Tiled2dMapVectorSourceVectorTileDataManager::Tiled2dMapVectorSourceVectorTileDataManager;
        using Tiled2dMapVectorSourceTileDataManager::createTileActor;
        int renderPassUpdates = 0;
        void pregenerateRenderPasses() override { ++renderPassUpdates; }
        void verifyReadyTileRefresh(const Tiled2dMapVersionedTileInfo &info, Actor<Tiled2dMapVectorTile> tile) {
            tiles[info].emplace_back(2, "extrusion", tile);
            tilesReady.insert(info);
            tileRenderObjectsMap[info].push_back({2, 2 << 16, {nullptr}});
            tileIsReady(info, "extrusion", WeakActor<Tiled2dMapVectorTile>(tile.unsafe()->mailbox, tile.unsafe()));
            REQUIRE(tileRenderObjectsMap.at(info).size() == 1);
            CHECK(tileRenderObjectsMap.at(info)[0].renderObjects.empty());
            tileIsReady(info, "extrusion", WeakActor<Tiled2dMapVectorTile>(tile.unsafe()->mailbox, tile.unsafe()));
            CHECK(renderPassUpdates == 0);
            flushRenderPasses();
            flushRenderPasses();
            CHECK(renderPassUpdates == 1);
        }
    };
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", R"({
      "version":8,"sources":{"probe":{"type":"vector","tiles":["https://example.test/{z}/{x}/{y}.pbf"]}},
      "layers":[
        {"id":"fill","type":"fill","source":"probe","paint":{"fill-color":"red"}},
        {"id":"pattern","type":"fill","source":"probe","paint":{"fill-pattern":"roof"}},
        {"id":"extrusion","type":"fill-extrusion","source":"probe","paint":{"fill-extrusion-height":20}}
      ]})", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    auto ready = Actor<Tiled2dMapVectorReadyManager>(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapSourceReadyInterface>());
    auto manager = Actor<Manager>(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapVectorLayer>(),
        parsed.mapDescription, nullptr, "probe", WeakActor<Tiled2dMapVectorSource>(), ready,
        std::make_shared<Tiled2dMapVectorStateManager>(*strings));
    manager.unsafe()->onAdded(map);
    const Tiled2dMapVersionedTileInfo info(Tiled2dMapTileInfo(RectCoord(Coord(4326,0,1,0), Coord(4326,1,0,0)),0,0,0,15,15),0);
    auto fill = manager.unsafe()->createTileActor(info, parsed.mapDescription->layers[0]);
    auto pattern = manager.unsafe()->createTileActor(info, parsed.mapDescription->layers[1]);
    auto extrusion = manager.unsafe()->createTileActor(info, parsed.mapDescription->layers[2]);
    CHECK(std::dynamic_pointer_cast<Tiled2dMapVectorPolygonTile>(fill.unsafe()));
    CHECK(std::dynamic_pointer_cast<Tiled2dMapVectorPolygonPatternTile>(pattern.unsafe()));
    CHECK(std::dynamic_pointer_cast<Tiled2dMapVectorPolygonExtrusionTile>(extrusion.unsafe()));
    CHECK_FALSE(std::dynamic_pointer_cast<PolygonVectorLayerDescription>(parsed.mapDescription->layers[2]));
    manager.unsafe()->verifyReadyTileRefresh(info, extrusion);
}

TEST_CASE("Extrusion welding preserves signed zero and contained triangle output", "[fill-extrusion]") {
    const std::vector<Vec2D> points{{0, 0}, {8, 0}, {8, 6}, {0, 6}};
    auto signedPoints = points;
    signedPoints[0] = {-0.0, -0.0};
    signedPoints[1].y = -0.0;
    signedPoints[3].x = -0.0;
    const std::vector<uint16_t> triangles{0, 1, 2, 0, 2, 3};
    for (double radius : {0.0, 1.0}) {
        auto original = PolygonExtrusionGeometry::build(points, triangles, RectD(-1, -1, 10, 8), radius, 2);
        auto changed = PolygonExtrusionGeometry::build(signedPoints, triangles, RectD(-2, -2, 12, 10), radius, 2);
        REQUIRE(original.indices == changed.indices);
        REQUIRE(original.vertices.size() == changed.vertices.size());
        for (size_t i = 0; i < original.vertices.size(); ++i) {
            const auto &a = original.vertices[i];
            const auto &b = changed.vertices[i];
            CHECK(a.position.x == b.position.x);
            CHECK(a.position.y == b.position.y);
            CHECK(a.normal.x == b.normal.x);
            CHECK(a.normal.y == b.normal.y);
            CHECK(a.inset.x == b.inset.x);
            CHECK(a.inset.y == b.inset.y);
            CHECK(a.drop == b.drop);
            CHECK(a.level == b.level);
            CHECK(a.normalUp == b.normalUp);
        }
    }
}

TEST_CASE("Extrusion line width builds a hollow wall with metric thickness", "[fill-extrusion][line-pattern]") {
    const std::vector<Vec2D> points{{0,0},{10,0},{10,10},{0,10}};
    const std::vector<uint16_t> indices{0,1,2,0,2,3};
    const RectD bounds(-5,-5,20,20);
    auto roofArea = [](const auto &mesh) {
        double area = 0;
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            auto a = mesh.vertices[mesh.indices[i]], b = mesh.vertices[mesh.indices[i+1]], c = mesh.vertices[mesh.indices[i+2]];
            if (a.wall == 0 && b.wall == 0 && c.wall == 0)
                area += std::abs(Vec2DHelper::crossProduct(a.position, b.position, c.position)) / 2;
        }
        return area;
    };
    CHECK(roofArea(PolygonExtrusionGeometry::build(points, indices, bounds, 0)) == Catch::Approx(100));
    auto wall = PolygonExtrusionGeometry::build(points, indices, bounds, 0, INFINITY, 2);
    CHECK(roofArea(wall) == Catch::Approx(80)); // 12×12 outside minus 8×8 inside.
    bool inside = false, outside = false;
    for (const auto &v : wall.vertices) {
        inside |= v.position.x == 1;
        outside |= v.position.x == -1;
        CHECK(v.position.x >= -1); CHECK(v.position.x <= 11);
        CHECK(std::isfinite(v.patternPosition.x));
    }
    CHECK(inside); CHECK(outside);
    for (size_t i = 0; i < wall.indices.size(); i += 3) {
        const auto &a = wall.vertices[wall.indices[i]], &b = wall.vertices[wall.indices[i+1]], &c = wall.vertices[wall.indices[i+2]];
        if (a.wall) {
            Vec2D normal((b.position.y-a.position.y)*(c.level-a.level)-(b.level-a.level)*(c.position.y-a.position.y),
                         (b.level-a.level)*(c.position.x-a.position.x)-(b.position.x-a.position.x)*(c.level-a.level));
            CHECK(normal * a.normal > 0);
        }
    }

    CHECK_THROWS_AS(PolygonExtrusionGeometry::build(points, indices, bounds, 0, INFINITY, -1), std::invalid_argument);
    CHECK_THROWS_AS(PolygonExtrusionGeometry::build(points, indices, bounds, 0, INFINITY, NAN), std::invalid_argument);
}

TEST_CASE("Extrusion wall patterns survive subdivision and tile clipping", "[fill-extrusion][line-pattern]") {
    const std::vector<Vec2D> points{{-2,1},{4,1},{4,9},{-2,9}};
    const std::vector<uint16_t> indices{0,1,2,0,2,3};
    for (double width : {0.0, 1.0}) {
        auto mesh = PolygonExtrusionGeometry::build(points, indices, RectD(0,0,2,10), 0, 0.5, width);
        REQUIRE_FALSE(mesh.indices.empty());
        bool clippedPattern = false;
        for (const auto &v : mesh.vertices) {
            CHECK(v.position.x >= 0); CHECK(v.position.x <= 2);
            if (v.wall && v.position.x == 0 && v.position.y < 2) {
                clippedPattern = true;
                // The first boundary segment starts at x=-2; clipping must retain distance, not restart at zero.
                CHECK(v.patternPosition.x > 1);
                CHECK(v.patternPosition.x < 3);
            }
        }
        CHECK(clippedPattern);
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto &a = mesh.vertices[mesh.indices[i]], &b = mesh.vertices[mesh.indices[i+1]], &c = mesh.vertices[mesh.indices[i+2]];
            if (a.wall) {
                CHECK_FALSE((a.position.x == b.position.x && b.position.x == c.position.x));
            }
        }
    }
    // No wall strip along an unbuffered source cut either.
    auto cut = PolygonExtrusionGeometry::build({{0,1},{4,1},{4,9},{0,9}}, indices, RectD(0,0,2,10), 0, INFINITY, 1);
    for (const auto &v : cut.vertices) CHECK_FALSE((v.wall && v.position.y > 2 && v.position.y < 8));
}

TEST_CASE("Extrusion line and pattern expressions track feature state", "[fill-extrusion][line-pattern]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("wall", R"({
      "version":8,"sources":{"s":{"type":"vector","tiles":["https://example.test/{z}/{x}/{y}.pbf"]}},
      "layers":[{"id":"wall","type":"fill-extrusion","source":"s","paint":{
        "fill-extrusion-line-width":["coalesce",["feature-state","width"],["get","width"]],
        "fill-extrusion-pattern":["get","material"]}}]})", nullptr, {}, strings, {});
    REQUIRE(result.mapDescription);
    auto layer = std::dynamic_pointer_cast<PolygonExtrusionVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer);
    CHECK(layer->getUsedKeys().containsUsedKey(strings->add("material")));
    CHECK(layer->getUsedKeys().isStateDependant());
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POLYGON,
        FeatureContext::mapType{{strings->add("width"), 2.0}, {strings->add("material"), std::string("brick")}}, 42);
    auto state = std::make_shared<Tiled2dMapVectorStateManager>(*strings);
    EvaluationContext context(18, 1, feature, state);
    CHECK(layer->style.getExtrusionLineWidth(context) == 2);
    CHECK(layer->style.extrusionPatternEvaluator.getResult(context, std::string()).value == "brick");
    state->setFeatureState("42", {{"width", VectorLayerFeatureInfoValue({}, 4.0, {}, {}, {}, {}, {})}});
    CHECK(layer->style.getExtrusionLineWidth(context) == 4);
    state->setFeatureState("42", {{"width", VectorLayerFeatureInfoValue({}, -1.0, {}, {}, {}, {}, {})}});
    CHECK(layer->style.getExtrusionLineWidth(context) == 0);
}

TEST_CASE("Wide extrusion walls do not turn buffered tile cuts into visible walls", "[fill-extrusion][line-pattern]") {
    auto mesh = PolygonExtrusionGeometry::build({{-0.1,1},{4,1},{4,9},{-0.1,9}},
        {0,1,2,0,2,3}, RectD(0,0,2,10), 0, 0.5, 2);
    REQUIRE_FALSE(mesh.indices.empty());
    for (const auto &v : mesh.vertices) CHECK_FALSE((v.wall && v.position.y > 2 && v.position.y < 8));
}

TEST_CASE("Sharp extrusion keeps supplied roof triangulation and normalizes winding", "[fill-extrusion]") {
    const std::vector<Vec2D> points{{0,0},{10,0},{10,10},{0,10},{5,5}};
    const std::vector<uint16_t> triangles{0,4,1,1,4,2,2,4,3,3,4,0};
    auto mesh = PolygonExtrusionGeometry::build(points, triangles, RectD(-1,-1,12,12), 0);
    size_t roofTriangles = 0;
    double area = 0;
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto &a = mesh.vertices[mesh.indices[i]], &b = mesh.vertices[mesh.indices[i+1]], &c = mesh.vertices[mesh.indices[i+2]];
        if (a.normalUp != 1 || b.normalUp != 1 || c.normalUp != 1) continue;
        ++roofTriangles;
        const double signedArea = Vec2DHelper::crossProduct(a.position,b.position,c.position) * 0.5;
        CHECK(signedArea > 0);
        area += signedArea;
    }
    CHECK(roofTriangles == 4);
    CHECK(area == Catch::Approx(100));
}

TEST_CASE("Extrusion subdivision preserves rounded-distance tie order", "[fill-extrusion]") {
    const double height = 4.3301270189221936;
    const std::vector<Vec2D> points{{0,0},{5,0},{2.5,height}};
    // Distinct squared lengths round to the same length. Keep the first edge on a tie.
    REQUIRE(Vec2DHelper::distanceSquared(points[0], points[1]) < Vec2DHelper::distanceSquared(points[1], points[2]));
    REQUIRE(Vec2DHelper::distance(points[0], points[1]) == Vec2DHelper::distance(points[1], points[2]));
    const auto mesh = PolygonExtrusionGeometry::build(points, {0,1,2}, RectD(-1,-1,7,7), 0, 4.95);
    REQUIRE(mesh.vertices.size() >= 3);
    CHECK(mesh.vertices[0].position.x == 3.75);
    CHECK(mesh.vertices[0].position.y == height * 0.5);
    CHECK(mesh.vertices[2].position.x == 2.5);
    CHECK(mesh.vertices[2].position.y == 0);
}
