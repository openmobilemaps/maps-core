#include "GeoJsonParser.h"
#include "LineHelper.h"
#include "geojsonvt.hpp"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "LineVectorLayerDescription.h"
#include "Tiled2dMapVectorStyleParser.h"
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "Tiled2dMapVectorLayer.h"
#include "MapScene.h"
#include "CoordinateSystemFactory.h"
#include "helper/TestScheduler.h"
#include "helper/CameraTestRenderingContext.h"
#include <catch2/catch_test_macros.hpp>

TEST_CASE("GeoJSON metrics retain original distance across clipped tiles and zooms", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto json = nlohmann::json::parse(R"({"type":"Feature","properties":{},"geometry":{"type":"LineString","coordinates":[[-170,10],[-100,10],[-10,10],[70,10],[170,10]]}})");
    Options options;
    options.lineMetrics = true;
    options.buffer = GENERATE(0, 64);
    GeoJSONVT source(GeoJsonParser::getGeoJson(json, *strings), strings, options);
    for (uint8_t z : {2, 3, 5}) {
        const unsigned count = 1u << z;
        double previous = 0;
        for (unsigned x = 0; x < count; ++x) {
            const unsigned y = unsigned((0.5 - std::asinh(std::tan(10 * M_PI / 180)) / (2 * M_PI)) * count);
            const auto &features = source.getTile(z, x, y).getFeatures();
            REQUIRE(features.size() == 1);
            const auto &feature = features.front();
            REQUIRE(feature->lineProgress.size() == feature->coordinates.size());
            const auto &progress = feature->lineProgress.front();
            if (options.buffer == 0) CHECK(progress.front() == Catch::Approx(previous).margin(1e-9));
            else CHECK(progress.front() <= previous + 1e-9);
            CHECK(progress.back() > progress.front());
            for (size_t i = 0; i < progress.size(); ++i) {
                const double longitude = feature->coordinates[0][i].x / (20037508.34 * 2) * 360;
                CHECK(progress[i] == Catch::Approx((longitude + 170) / 340).margin(1e-9));
            }
            previous = progress.back();
        }
        CHECK(previous == Catch::Approx(1));
    }
    options.lineMetrics = false;
    GeoJSONVT noMetrics(GeoJsonParser::getGeoJson(json, *strings), strings, options);
    CHECK(noMetrics.getTile(0, 0, 0).getFeatures().front()->lineProgress.empty());
}

TEST_CASE("Clipping reentrant lines preserves separate metric ranges", "[line-gradient]") {
    auto context = std::make_shared<FeatureContext>(vtzero::GeomType::LINESTRING, FeatureContext::mapType{}, uint64_t(1));
    auto line = std::make_shared<GeoJsonGeometry>(context,
        std::vector<std::vector<Coord>>{{{-1, 0, 0, 1}, {-1, 1, 0, 1}, {-1, 0, 1, 1}}},
        std::vector<std::vector<std::vector<Coord>>>{});
    line->lineProgress = {{0, 0.5, 1}};
    auto clipped = clipper<0>(0.25, 0.75).clip(line);
    REQUIRE(clipped->lineProgress.size() == 2);
    CHECK(clipped->lineProgress[0][0] == Catch::Approx(0.125));
    CHECK(clipped->lineProgress[0][1] == Catch::Approx(0.375));
    CHECK(clipped->lineProgress[1][0] == Catch::Approx(0.625));
    CHECK(clipped->lineProgress[1][1] == Catch::Approx(0.875));
}

TEST_CASE("Style JSON parses line-gradient and evaluates whole-line progress", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto json = nlohmann::json::parse(R"({"version":8,"sources":{"route":{"type":"geojson","lineMetrics":true,"data":{"type":"LineString","coordinates":[[-10,10],[10,10]]}}},"layers":[{"id":"route","type":"line","source":"route","paint":{"line-gradient":["interpolate",["linear"],["line-progress"],0,"red",1,"blue"]}}]})");
    auto parse = [&] { return Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", json.dump(), nullptr, {}, strings, {}); };
    auto result = parse();
    REQUIRE(result.mapDescription);
    auto layer = std::dynamic_pointer_cast<LineVectorLayerDescription>(result.mapDescription->layers.front());
    REQUIRE(layer);
    REQUIRE(layer->style.lineGradient);
    CHECK_FALSE(layer->style.isSimpleLine());
    auto feature = std::make_shared<FeatureContext>();
    EvaluationContext context(1, 1, feature, nullptr);
    context.lineProgress = 0.25;
    auto color = layer->style.lineGradient->evaluateOr(context, Color(0, 0, 0, 0));
    CHECK(color.r == Catch::Approx(0.75));
    CHECK(color.b == Catch::Approx(0.25));
    json["sources"]["route"]["lineMetrics"] = false;
    result = parse();
    layer = std::dynamic_pointer_cast<LineVectorLayerDescription>(result.mapDescription->layers.front());
    CHECK_FALSE(layer->style.lineGradient);
}

TEST_CASE("MultiLineString metrics restart per component and handle zero-length lines", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto json = nlohmann::json::parse(R"({"type":"MultiLineString","coordinates":[[[-10,10],[0,10],[10,10]],[[20,10],[30,10]],[[40,10],[40,10]]]})");
    Options options;
    options.lineMetrics = true;
    GeoJSONVT source(GeoJsonParser::getGeoJson(json, *strings), strings, options);
    const auto &features = source.getTile(0, 0, 0).getFeatures();
    REQUIRE(features.size() == 1);
    const auto &metrics = features.front()->lineProgress;
    REQUIRE(metrics.size() == 3);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(metrics[i].front() == 0.0);
        CHECK(metrics[i].back() == 1.0);
    }
    for (double p : metrics[2]) CHECK(p == 0.0);
}

TEST_CASE("Dashed gradients and trim offsets coexist without requiring explicit trim metrics", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto json = nlohmann::json::parse(R"({"version":8,"sources":{"route":{"type":"geojson","lineMetrics":true,"data":{"type":"LineString","coordinates":[[-10,10],[10,10]]}}},"layers":[{"id":"route","type":"line","source":"route","paint":{"line-dasharray":[2,1],"line-gradient":["interpolate",["linear"],["line-progress"],0,"red",1,"blue"],"line-trim-offset":[0.1234567,1]}}]})");
    auto parse = [&] {
        auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", json.dump(), nullptr, {}, strings, {});
        REQUIRE(result.mapDescription);
        return std::dynamic_pointer_cast<LineVectorLayerDescription>(result.mapDescription->layers.front());
    };
    auto layer = parse();
    REQUIRE(layer);
    REQUIRE(layer->style.lineGradient);
    CHECK(layer->style.requiresLineMetrics());
    CHECK_FALSE(layer->style.isSimpleLine());
    EvaluationContext context(1, 1, std::make_shared<FeatureContext>(), nullptr);
    const auto trim = layer->style.getLineTrimOffset(context);
    REQUIRE(trim.size() == 2);
    CHECK(trim[0] == Catch::Approx(0.1234567).margin(1e-7));
    CHECK(trim[1] == 1.0f);
    CHECK(layer->style.getLineDashArray(context) == std::vector<float>{2, 1});

    json["layers"][0]["paint"].erase("line-gradient");
    json["sources"]["route"].erase("lineMetrics");
    layer = parse();
    CHECK(layer->style.requiresLineMetrics());
    CHECK_FALSE(layer->style.isSimpleLine());

    json["layers"][0]["paint"]["line-trim-offset"] = {1, 1};
    layer = parse();
    CHECK(layer->style.getLineTrimOffset(context) == std::vector<float>{1, 1});
    json["layers"][0]["paint"].erase("line-trim-offset");
    layer = parse();
    CHECK_FALSE(layer->style.requiresLineMetrics());
    CHECK(layer->style.getLineTrimOffset(context) == std::vector<float>{0, 0});
}

TEST_CASE("Line progress is rejected outside gradient expressions", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    Tiled2dMapVectorStyleParser ordinary(*strings);
    Tiled2dMapVectorStyleParser gradient(*strings, true);
    const auto expression = nlohmann::json::parse(R"(["interpolate",["linear"],["line-progress"],0,"red",1,"blue"])");
    CHECK_FALSE(ordinary.parseValue(expression));
    REQUIRE(gradient.parseValue(expression));
    CHECK(ordinary.parseValue(nlohmann::json::parse(R"(["literal",["line-progress"]])")));
}

TEST_CASE("Trim color and fade are layer-level premultiplied uniforms", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    Tiled2dMapVectorStyleParser parser(*strings);
    LineVectorStyle style;
    style.lineTrimOffsetEvaluator.updateValue(parser.parseValue(nlohmann::json::parse("[0.2,0.8]")));
    style.lineTrimFadeEvaluator.updateValue(parser.parseValue(nlohmann::json::parse("[0.1,0.15]")));
    style.lineTrimColorEvaluator.updateValue(parser.parseValue("rgba(255,0,0,0.5)"));
    auto feature = std::make_shared<FeatureContext>();
    const auto trim = style.getLineTrim(EvaluationContext(1, 1, feature, nullptr));
    CHECK(trim[0] == Catch::Approx(0.2)); CHECK(trim[1] == Catch::Approx(0.8));
    CHECK(trim[2] == Catch::Approx(0.1)); CHECK(trim[3] == Catch::Approx(0.15));
    CHECK(trim[4] == Catch::Approx(0.5)); CHECK(trim[5] == 0); CHECK(trim[6] == 0); CHECK(trim[7] == Catch::Approx(0.5));
    style.lineTrimOffsetEvaluator.updateValue(nullptr);
    CHECK(style.getLineTrim(EvaluationContext(1, 1, feature, nullptr)) == std::array<float, 8>{});
}

TEST_CASE("Metric source capability remains valid across data replacement", "[line-gradient]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto data = nlohmann::json::parse(R"({"type":"LineString","coordinates":[[-10,10],[10,10]]})");
    for (bool enabled : {false, true}) {
        Options options; options.lineMetrics = enabled;
        auto source = std::make_shared<GeoJSONVT>(GeoJsonParser::getGeoJson(data, *strings), strings, options);
        LineVectorStyle style;
        CHECK(style.supportsSource(source));
        style.lineTrimOffsetEvaluator.updateValue(std::make_shared<StaticValue>(std::vector<float>{0, 1}));
        CHECK(style.supportsSource(source) == enabled);
        source->reload(GeoJsonParser::getGeoJson(data, *strings));
        CHECK(style.supportsSource(source) == enabled);
        CHECK(source->getTile(0, 0, 0).getFeatures().front()->lineProgress.empty() == !enabled);
    }
}

TEST_CASE("Style replacement without source metrics preserves the active layer", "[line-gradient]") {
    struct Layer : Tiled2dMapVectorLayer {
        using Tiled2dMapVectorLayer::Tiled2dMapVectorLayer;
        void configure(const std::shared_ptr<VectorMapDescription> &description, const std::shared_ptr<MapInterface> &map) {
            setMapDescription(description);
            mapInterface = map;
        }
    };
    const bool metrics = GENERATE(false, true);
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto json = nlohmann::json::parse(R"({"version":8,"sources":{"route":{"type":"geojson","data":{"type":"LineString","coordinates":[[-10,10],[10,10]]}}},"layers":[{"id":"line","type":"line","source":"route","paint":{"line-color":"red"}}]})");
    json["sources"]["route"]["lineMetrics"] = metrics;
    auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", json.dump(), nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    auto description = parsed.mapDescription;
    auto original = description->layers.front();
    auto replacement = std::dynamic_pointer_cast<LineVectorLayerDescription>(std::shared_ptr<VectorLayerDescription>(original->clone()));
    replacement->style.lineTrimOffsetEvaluator.updateValue(std::make_shared<StaticValue>(std::vector<float>{0.5, 1}));
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 160, false);
    auto layer = std::make_shared<Layer>("test", std::nullopt, std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    layer->configure(description, map);
    layer->updateLayerDescription(replacement);
    CHECK(description->layers.front() == (metrics ? replacement : original));
    description->layers.front() = original;
    layer->updateLayerDescriptions({replacement});
    CHECK(description->layers.front() == (metrics ? replacement : original));
}

TEST_CASE("Globe subdivision keeps coordinates and metrics aligned", "[line-gradient]") {
    const std::vector<Vec2D> points{{0, 0}, {3, 4}, {3, 4}, {10, 8}};
    const std::vector<double> progress{0.1, 0.4, 0.4, 0.9};
    std::vector<double> subdivided;
    const auto coordinates = LineHelper::subdividePolyline(points, 2, &progress, &subdivided);
    CHECK(coordinates == LineHelper::subdividePolyline(points, 2));
    REQUIRE(coordinates.size() == subdivided.size());
    CHECK(subdivided.front() == progress.front());
    CHECK(subdivided.back() == progress.back());
    CHECK(subdivided[1] == Catch::Approx(0.2));
    CHECK(std::is_sorted(subdivided.begin(), subdivided.end()));
    const std::vector<double> invalid{0};
    CHECK_THROWS_AS(LineHelper::subdividePolyline(points, 2, &invalid, &subdivided), std::invalid_argument);
}
