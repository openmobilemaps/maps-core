#include "GeoJsonParser.h"
#include "geojsonvt.hpp"
#include "Tiled2dMapVectorStateManager.h"
#include "helper/TestData.h"

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <random>
#include <tuple>

/** Helper to capture std::ostream (std::cout or std::cerr) into a string.
 * Captures writes to stream until destroyed.
 */
class OstreamCapture {
  public:
    OstreamCapture(std::ostream &stream_)
        : stream(stream_)
        , origBuf(stream.rdbuf()) {
        stream.rdbuf(capture.rdbuf());
    }

    ~OstreamCapture() { stream.rdbuf(origBuf); }

    std::string get() const { return capture.str(); }

  private:
    std::ostream &stream;
    std::stringstream capture;
    std::streambuf *origBuf;
};

TEST_CASE("GeoJSON Parser valid") {
    struct ExpectedGeometry {
        vtzero::GeomType type;
        std::vector<size_t> numCoordinates;
        std::vector<size_t> numHoles;
        size_t numProperties;
    };
    struct TestCase {
        const char *file;
        std::vector<ExpectedGeometry> expectedGeometries;
        bool expectedHasOnlyPoints;
        size_t expectedNumErrorMessages;
    };

    auto testCase = GENERATE(
        TestCase{
            .file = "geojson/featurecollection.json",
            .expectedGeometries =
                {
                    {
                        .type = vtzero::GeomType::POINT,
                        .numCoordinates = {1},
                        .numProperties = 1,
                    },
                    {
                        .type = vtzero::GeomType::LINESTRING,
                        .numCoordinates = {4},
                        .numProperties = 2,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {5},
                        .numHoles = {0},
                        .numProperties = 2,
                    },
                },
            .expectedHasOnlyPoints = false,
        },
        TestCase{
            .file = "geojson/featurecollection_noprops.json",
            .expectedGeometries =
                {
                    {
                        .type = vtzero::GeomType::POINT,
                        .numCoordinates = {1},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::LINESTRING,
                        .numCoordinates = {4},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {5},
                        .numHoles = {0},
                        .numProperties = 0,
                    },
                },
            .expectedHasOnlyPoints = false,
        },
        TestCase{
            .file = "geojson/featurecollection_partially-invalid.json",
            .expectedGeometries =
                {
                    // 0: invalid Feature/Point is skipped
                    // 1: invalid Point is skipped
                    // 2: Point is accepted, even if "type": "Feature" is missing
                    {
                        .type = vtzero::GeomType::POINT,
                        .numCoordinates = {1},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::LINESTRING,
                        .numCoordinates = {4},
                        .numProperties = 2,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {5},
                        .numHoles = {0},
                        .numProperties = 2,
                    },
                },
            .expectedHasOnlyPoints = false,
            .expectedNumErrorMessages = 2,
        },
        TestCase{
            .file = "geojson/featurecollection_all-types.json",
            .expectedGeometries =
                {
                    {
                        .type = vtzero::GeomType::POINT,
                        .numCoordinates = {1},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::LINESTRING,
                        .numCoordinates = {3},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {5},
                        .numHoles = {0},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {5},
                        .numHoles = {1},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::POINT,
                        .numCoordinates =
                            {
                                1,
                                1,
                                1,
                                1,
                            },
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::LINESTRING,
                        .numCoordinates = {3, 4},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {4, 5},
                        .numHoles = {0, 0},
                        .numProperties = 0,
                    },
                    {
                        .type = vtzero::GeomType::POLYGON,
                        .numCoordinates = {4, 6},
                        .numHoles = {0, 2},
                        .numProperties = 0,
                    },
                    // [8] skipped, unsupported GeometryCollection
                },
            .expectedHasOnlyPoints = false,
            .expectedNumErrorMessages = 1,
        },
        TestCase{
            .file = "geojson/feature.json",
            .expectedGeometries = {{
                .type = vtzero::GeomType::POINT,
                .numCoordinates = {1},
                .numProperties = 6, // 8 defined in json, 2 skipped (empty array, object property)
            }},
            .expectedHasOnlyPoints = true,
        },
        TestCase{
            .file = "geojson/point.json",
            .expectedGeometries = {{
                .type = vtzero::GeomType::POINT,
                .numCoordinates = {1},
                .numProperties = 0,
            }},
            .expectedHasOnlyPoints = true,
        },
        TestCase{
            .file = "geojson/multipolygon.json",
            .expectedGeometries = {{
                .type = vtzero::GeomType::POLYGON,
                .numCoordinates = {4, 6},
                .numHoles = {0, 2},
                .numProperties = 0,
            }},
            .expectedHasOnlyPoints = false,
        });

    const bool incremental = GENERATE(false, true);
    CAPTURE(incremental);
    SECTION(testCase.file) {
        const std::string jsonString = TestData::readFileToString(testCase.file);
        const auto json = nlohmann::json::parse(jsonString, nullptr, true, true);
        StringInterner stringTable = ValueKeys::newStringInterner();

        std::string log;
        std::shared_ptr<GeoJson> geoJson;
        {
            OstreamCapture logCapture(std::cout);
            geoJson = incremental ? GeoJsonParser::getGeoJsonFromString(jsonString, stringTable)
                                  : GeoJsonParser::getGeoJson(json, stringTable);
            log = logCapture.get();
        }

        REQUIRE(geoJson->geometries.size() == testCase.expectedGeometries.size());
        for (size_t i = 0; i < testCase.expectedGeometries.size(); i++) {
            const auto &actual = geoJson->geometries[i];
            const auto &expected = testCase.expectedGeometries[i];
            CHECK(actual->featureContext->geomType == expected.type);
            // Check number of coordinates for each nested object:
            std::vector<size_t> actualNumCoordinates;
            for (auto &objCoordinates : actual->coordinates) {
                actualNumCoordinates.push_back(objCoordinates.size());
            }
            CHECK(actualNumCoordinates == expected.numCoordinates);
            if (expected.type == vtzero::GeomType::POLYGON) {
                REQUIRE(actual->holes.size() == actual->coordinates.size());
                // Check number of holes for each nested polygon:
                std::vector<size_t> actualNumHoles;
                for (auto &objHoles : actual->holes) {
                    actualNumHoles.push_back(objHoles.size());
                }
                CHECK(actualNumHoles == expected.numHoles);
            } else {
                CHECK(actual->holes.empty());
            }
            // identifier and $type are derived from FeatureContext::identifier/geomType on lookup
            // rather than stored in propertiesMap (see FeatureContext::getValue)
            CHECK(actual->featureContext->propertiesMap.size() == expected.numProperties);
        }
        CHECK(geoJson->hasOnlyPoints == testCase.expectedHasOnlyPoints);

        size_t numErrorMessages = 0;
        const char *errorStr = "ERROR: ";
        for (size_t it = log.find(errorStr); it != std::string::npos; it = log.find(errorStr, it + 1)) {
            ++numErrorMessages;
        }
        CAPTURE(log);
        CHECK(numErrorMessages == testCase.expectedNumErrorMessages);
    }
}

TEST_CASE("GeoJSON Parser invalid") {
    auto file = GENERATE("geojson/invalid/featurecollection_features-not-array.json",
                         "geojson/invalid/feature_unsupported-mixed-type-array.json",
                         "geojson/invalid/geometrycollection_unsupported.json", 
                         "geojson/invalid/point_coords-short.json",
                         "geojson/invalid/point_coords-string.json");

    SECTION(file) {
        const std::string jsonString = TestData::readFileToString(file);
        // files are valid json, no exception expected here.
        auto json = nlohmann::json::parse(jsonString, nullptr, true, true);
        StringInterner stringTable = ValueKeys::newStringInterner();
        REQUIRE_THROWS_AS(GeoJsonParser::getGeoJson(json, stringTable), nlohmann::json::exception);
        REQUIRE_THROWS_AS(GeoJsonParser::getGeoJsonFromString(jsonString, stringTable), nlohmann::json::exception);
    }
}

TEST_CASE("GeoJSON Parser Points") {
    SECTION("skip everything but Point") {
        auto file = "geojson/featurecollection_all-types.json";
        const std::string jsonString = TestData::readFileToString(file);
        auto json = nlohmann::json::parse(jsonString, nullptr, true, true);
        auto points = GeoJsonParser::getPointsWithProperties(json);
        REQUIRE(points.size() == 1);
        REQUIRE(points[0].featureInfo.identifier == "point0");
    }

    SECTION("properties") {
        auto file = "geojson/featurecollection_points.json";
        const std::string jsonString = TestData::readFileToString(file);
        auto json = nlohmann::json::parse(jsonString, nullptr, true, true);
        std::string log;
        std::vector<GeoJsonPoint> points;
        {
            OstreamCapture logCapture{std::cout};
            points = GeoJsonParser::getPointsWithProperties(json);
            log = logCapture.get();
        }
        REQUIRE(points.size() == 3);
        CHECK(points[0].featureInfo.identifier == "point0");
        CHECK(points[0].featureInfo.properties.size() == 0);

        CHECK(points[1].featureInfo.identifier == "point1");
        CHECK(points[1].featureInfo.properties.size() == 0);

        CHECK(points[2].featureInfo.identifier == "point2");
        auto &props2 = points[2].featureInfo.properties;
        CHECK(props2.at("prop_string").stringVal == "value0");
        CHECK(props2.at("prop_number_integer").intVal == 1);
        CHECK(props2.at("prop_number_float").doubleVal == 1.5);
        CHECK(props2.at("prop_bool").boolVal == false);
        CHECK(props2.at("prop_string_array").listStringVal == std::vector<std::string>{"this", "that"});
        CHECK(props2.at("prop_number_array").listFloatVal == std::vector<float>{1.f, 2.f, 3.f});
        CHECK(props2.size() == 6);

        CAPTURE(log);
        CHECK(std::count(log.begin(), log.end(), '\n') == 1);
    }

    SECTION("benchmark") {
        // generate a geojson with many points.
        const size_t numPoints = 10000;
        nlohmann::json geoJson;
        {
            std::default_random_engine rndE{Catch::getSeed()};
            std::uniform_real_distribution<float> distr(-10000.f, 10000.f);

            geoJson["type"] = "FeatureCollection";
            for (size_t i = 0; i < numPoints; i++) {
                auto &feature = geoJson["features"][i];
                feature["type"] = "Feature";
                feature["id"] = std::string("point") + std::to_string(i);

                feature["geometry"]["type"] = "Point";
                feature["geometry"]["coordinates"] = std::vector<float>{distr(rndE), distr(rndE)},

                feature["properties"]["testvalue"] = std::string("property_value_") + std::to_string(i);
            }
        }
        // sanity check
        {
            auto points = GeoJsonParser::getPointsWithProperties(geoJson);
            REQUIRE(points.size() == numPoints);
        }

        BENCHMARK("load many points") { return GeoJsonParser::getPointsWithProperties(geoJson); };
    }
}

TEST_CASE("GeoJSON Parser Lines") {
    SECTION("skip everything but LineString") {
        auto file = "geojson/featurecollection_all-types.json";
        const std::string jsonString = TestData::readFileToString(file);
        auto json = nlohmann::json::parse(jsonString, nullptr, true, true);
        auto lines = GeoJsonParser::getLinesWithProperties(json);
        REQUIRE(lines.size() == 1);
        REQUIRE(lines[0].featureInfo.identifier == "line0");
        REQUIRE(lines[0].points.size() == 3);
    }

    SECTION("properties") {
        auto file = "geojson/featurecollection_lines.json";
        const std::string jsonString = TestData::readFileToString(file);
        auto json = nlohmann::json::parse(jsonString, nullptr, true, true);
        std::string log;
        std::vector<GeoJsonLine> lines;
        {
            OstreamCapture logCapture{std::cout};
            lines = GeoJsonParser::getLinesWithProperties(json);
            log = logCapture.get();
        }
        REQUIRE(lines.size() == 3);
        CHECK(lines[0].featureInfo.identifier == "line0");
        CHECK(lines[0].points.size() == 3);
        CHECK(lines[0].featureInfo.properties.size() == 0);

        CHECK(lines[1].featureInfo.identifier == "line1");
        CHECK(lines[1].points.size() == 4);
        CHECK(lines[1].featureInfo.properties.size() == 0);

        CHECK(lines[2].featureInfo.identifier == "line2");
        CHECK(lines[2].points.size() == 5);
        auto &props2 = lines[2].featureInfo.properties;
        CHECK(props2.at("prop_string").stringVal == "value0");
        CHECK(props2.at("prop_number_integer").intVal == 1);
        CHECK(props2.at("prop_number_float").doubleVal == 1.5);
        CHECK(props2.at("prop_bool").boolVal == false);
        CHECK(props2.at("prop_string_array").listStringVal == std::vector<std::string>{"this", "that"});
        CHECK(props2.at("prop_number_array").listFloatVal == std::vector<float>{1.f, 2.f, 3.f});
        CHECK(props2.size() == 6);

        CAPTURE(log);
        CHECK(std::count(log.begin(), log.end(), '\n') == 1);
    }
}

TEST_CASE("GeoJSON numeric IDs address feature state", "[geojson][feature-state]") {
    const auto identifier = GENERATE(uint64_t(0), uint64_t(4444), uint64_t(5555), uint64_t(6666),
                                     std::numeric_limits<uint64_t>::max());
    StringInterner strings;
    const auto json = nlohmann::json::parse(
        R"({"type":"Feature","geometry":{"type":"Point","coordinates":[9,47]},"properties":{}})");
    auto feature = json;
    feature["id"] = identifier;
    const auto parsed = GeoJsonParser::getGeoJson(feature, strings);
    REQUIRE(parsed->geometries.size() == 1);
    const auto context = parsed->geometries.front()->featureContext;
    REQUIRE(context->identifier == identifier);
    REQUIRE(context->hasCustomId);

    Tiled2dMapVectorStateManager state(strings);
    state.setFeatureState(std::to_string(identifier), {{"selected", VectorLayerFeatureInfoValue(
        std::nullopt, std::nullopt, std::nullopt, true, std::nullopt, std::nullopt, std::nullopt)}});
    REQUIRE(state.getFeatureState(context->identifier).size() == 1);
}

TEST_CASE("Incremental GeoJSON parsing preserves duplicate keys and root ordering", "[geojson][memory]") {
    StringInterner strings = ValueKeys::newStringInterner();
    const std::string feature = R"({"id":18446744073709551615,"properties":{"name":"first","name":"last","enabled":true,"empty":null,"values":[1.5,2],"labels":["a","b"]},"geometry":{"type":"Point","coordinates":[9,47]}})";
    const std::vector<std::string> documents = {
        "{\"features\":[" + feature + "],\"type\":\"FeatureCollection\"}",
        "{\"type\":\"FeatureCollection\",\"features\":[null],\"features\":[" + feature + "]}",
        "{\"features\":[" + feature + "],\"type\":\"Point\",\"type\":\"FeatureCollection\"}",
        "{/* comment */\"type\":\"FeatureCollection\",\"features\":[[],null,42," + feature + "]}",
        "{\"features\":[" + feature + "],\"metadata\":{\"features\":[[1],null]},\"type\":\"FeatureCollection\"}",
        "{\"features\":[null],\"features\":{},\"features\":[" + feature + "],\"type\":\"FeatureCollection\"}",
        "{\"type\":\"FeatureCollection\",\"features\":[true,1.5,\"invalid\",[[null]]," + feature + "]}"
    };
    for (const auto &document : documents) {
        CAPTURE(document);
        std::shared_ptr<GeoJson> actual, expected;
        std::string incrementalLog, fullLog;
        {
            OstreamCapture capture(std::cout);
            actual = GeoJsonParser::getGeoJsonFromString(document, strings);
            incrementalLog = capture.get();
        }
        {
            OstreamCapture capture(std::cout);
            expected = GeoJsonParser::getGeoJson(nlohmann::json::parse(document, nullptr, true, true), strings);
            fullLog = capture.get();
        }
        REQUIRE(actual->geometries.size() == 1);
        CHECK(actual->geometries.front()->featureContext->identifier == std::numeric_limits<uint64_t>::max());
        CHECK(actual->geometries.front()->featureContext->propertiesMap == expected->geometries.front()->featureContext->propertiesMap);
        CHECK(actual->geometries.front()->featureContext->getFeatureInfo(strings).properties.at("name").stringVal == "last");
        CHECK(incrementalLog == fullLog);
    }
    const auto empty = GeoJsonParser::getGeoJsonFromString(
        "{\"type\":\"FeatureCollection\",\"features\":[" + feature + "],\"features\":[]}", strings);
    CHECK(empty->geometries.empty());
    REQUIRE_THROWS_AS(GeoJsonParser::getGeoJsonFromString(
        "{\"type\":\"FeatureCollection\",\"features\":[" + feature + "],\"features\":null}", strings), nlohmann::json::exception);
    REQUIRE_THROWS_AS(GeoJsonParser::getGeoJsonFromString(
        "{\"type\":\"FeatureCollection\",\"features\":[" + feature + "]", strings), nlohmann::json::parse_error);
    REQUIRE_THROWS_AS(GeoJsonParser::getGeoJsonFromString(
        "{\"type\":\"FeatureCollection\",\"features\":[" + feature + "]} false", strings), nlohmann::json::parse_error);
}

TEST_CASE("GeoJSON point sources retain spatial zooms and feature identity", "[geojson][memory]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto parse = [&] (const char *data) { return GeoJsonParser::getGeoJson(nlohmann::json::parse(data), *strings); };
    const char *data = R"({"type":"FeatureCollection","features":[
        {"type":"Feature","id":1,"properties":{"name":"west"},"geometry":{"type":"Point","coordinates":[-100,45]}},
        {"type":"Feature","id":2,"properties":{"name":"east"},"geometry":{"type":"Point","coordinates":[100,45]}},
        {"type":"Feature","id":3,"properties":{"name":"boundary"},"geometry":{"type":"Point","coordinates":[0,45]}}
    ]})";
    Options options;
    options.maxZoom = 12;
    options.buffer = 0;
    GeoJSONVT source(parse(data), strings, options);
    REQUIRE(source.getMaxZoom() == 12);
    REQUIRE(source.getTile(0, 0, 0).getFeatures().size() == 3);
    const auto &west = source.getTile(1, 0, 0).getFeatures();
    REQUIRE(west.size() == 1);
    CHECK(west.front()->featureContext->identifier == 1);
    // A zero-buffer boundary belongs to exactly one tile, preserving the complete feature set.
    const auto &east = source.getTile(1, 1, 0).getFeatures();
    REQUIRE(east.size() == 2);
    CHECK(east[0]->featureContext->identifier == 2);
    CHECK(east[1]->featureContext->identifier == 3);
    // Descendants retain the same context: selection properties and feature state keep their identity.
    const auto &local = source.getTile(12, 910, 1473).getFeatures();
    REQUIRE(local.size() == 1);
    CHECK(local.front()->featureContext == west.front()->featureContext);
    CHECK(local.front()->featureContext->getFeatureInfo(*strings).properties.at("name").stringVal == "west");
    CHECK(source.getTile(12, 0, 0).getFeatures().empty());
    REQUIRE_THROWS(source.getTile(13, 0, 0));

    source.reload(parse(R"({"type":"Feature","id":4,"properties":{},"geometry":{"type":"Point","coordinates":[100,45]}})"));
    CHECK(source.getMaxZoom() == 12);
    CHECK(source.getTile(1, 0, 0).getFeatures().empty());
    REQUIRE(source.getTile(1, 1, 0).getFeatures().size() == 1);
    CHECK(source.getTile(1, 1, 0).getFeatures().front()->featureContext->identifier == 4);
}

TEST_CASE("GeoJSON point tiles keep boundary buffers and explicit zoom limits", "[geojson][memory]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto data = nlohmann::json::parse(R"({"type":"MultiPoint","coordinates":[[-1,45],[0,45],[1,45]]})");
    Options options;
    options.minZoom = 1;
    options.maxZoom = 1;
    options.buffer = 64;
    GeoJSONVT source(GeoJsonParser::getGeoJson(data, *strings), strings, options);
    CHECK(source.getMinZoom() == 1);
    CHECK(source.getMaxZoom() == 1);
    for (uint32_t x : {0u, 1u}) {
        const auto &features = source.getTile(1, x, 0).getFeatures();
        REQUIRE(features.size() == 1);
        size_t count = 0;
        for (const auto &part : features.front()->coordinates) count += part.size();
        CHECK(count == 3);
    }
    REQUIRE_THROWS(source.getTile(2, 0, 0));

    // maxZoom=0 must terminate index construction without descending below the configured limit.
    options.minZoom = 0;
    options.maxZoom = 0;
    GeoJSONVT world(GeoJsonParser::getGeoJson(data, *strings), strings, options);
    REQUIRE(world.getTile(0, 0, 0).getFeatures().size() == 1);
    REQUIRE_THROWS(world.getTile(1, 0, 0));
}

TEST_CASE("GeoJSON index tiles defer render geometry", "[geojson][memory]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto data = GeoJsonParser::getGeoJson(nlohmann::json::parse(
        R"({"type":"MultiPoint","coordinates":[[-100,45],[-99,45],[100,45]]})"), *strings);
    convert(data->geometries, 0.0, CoordinateSystemIdentifiers::EPSG4326());
    InternalTile tile(data->geometries, 0, 0, 0, 4096, 0.0);
    CHECK(tile.tile.num_points == 3);
    CHECK(tile.tile.features.empty());
    const auto &rendered = tile.computeTile();
    REQUIRE(rendered.features.size() == 1);
    CHECK(rendered.num_points == 3);
    CHECK(rendered.features.front()->featureContext == data->geometries.front()->featureContext);
    CHECK(rendered.features.front()->coordinates.front().front().systemIdentifier == CoordinateSystemIdentifiers::EPSG3857());
    CHECK(&tile.computeTile() == &rendered);
}

TEST_CASE("Owning GeoJSON point tiles match buffered legacy tiles without retaining visited geometry", "[geojson][memory]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto data = nlohmann::json::parse(R"({"type":"FeatureCollection","features":[
        {"id":1,"properties":{"name":"west"},"geometry":{"type":"Point","coordinates":[-100,45]}},
        {"id":2,"properties":{},"geometry":{"type":"MultiPoint","coordinates":[[-1,45],[0,45],[1,45]]}},
        {"id":3,"properties":{},"geometry":{"type":"Point","coordinates":[100,-45]}}
    ]})");
    Options options;
    options.maxZoom = 5;
    options.buffer = GENERATE(0, 64, 1024);
    GeoJSONVT source(GeoJsonParser::getGeoJson(data, *strings), strings, options);
    const auto &world = source.getTile(0, 0, 0).getFeatures();
    const auto firstWorldFeature = world.front();
    // Occupied, boundary, empty and wrapped tiles at low and high zoom.
    for (const auto &[z, x, y] : std::vector<std::tuple<uint8_t, uint32_t, uint32_t>>{
             {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {1, 0, 1}, {1, 1, 1},
             {5, 7, 11}, {5, 15, 11}, {5, 16, 11}, {5, 24, 20}, {5, 0, 0}}) {
        CAPTURE(z, x, y, options.buffer);
        const auto &expected = source.getTile(z, x, y).getFeatures();
        std::weak_ptr<GeoJsonGeometry> temporary;
        {
            const auto actual = source.getTileFeatures(z, x + (1u << z), y);
            REQUIRE(actual.size() == expected.size());
            for (size_t i = 0; i < actual.size(); ++i) {
                CHECK(actual[i]->featureContext == expected[i]->featureContext);
                CHECK(actual[i]->coordinates == expected[i]->coordinates);
            }
            if (!actual.empty()) temporary = actual.front();
        }
        CHECK(temporary.expired());
    }
    CHECK(world.front() == firstWorldFeature); // owning requests never invalidate legacy references
    REQUIRE_THROWS(source.getTileFeatures(options.maxZoom + 1, 0, 0));
    auto replacement = GeoJsonParser::getGeoJsonFromString(
        R"({"type":"Feature","id":9,"properties":{},"geometry":{"type":"Point","coordinates":[90,45]}})", *strings);
    source.reload(replacement);
    const auto reloaded = source.getTileFeatures(1, 1, 0);
    REQUIRE(reloaded.size() == 1);
    CHECK(reloaded.front()->featureContext->identifier == 9);
    CHECK(source.getTileFeatures(1, 0, 0).empty());
}

TEST_CASE("Point source initialization stays at the root with a high minimum zoom", "[geojson][memory]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto data = GeoJsonParser::getGeoJsonFromString(
        R"({"type":"Feature","id":1,"properties":{},"geometry":{"type":"Point","coordinates":[-100,45]}})", *strings);
    auto geometry = data->geometries.front();
    const auto initialOwners = geometry.use_count();
    Options options;
    options.minZoom = 12;
    options.maxZoom = 14;
    options.indexMaxPoints = 0; // Also exercise a feed exceeding the initial index point limit.
    GeoJSONVT source(data, strings, options);
    // Initialization must not multiply geometry owners across the high-minimum-zoom subtree.
    CHECK(geometry.use_count() <= initialOwners + 3);
    CHECK(source.getMinZoom() == 12);
    const auto owned = source.getTileFeatures(12, 910, 1473);
    REQUIRE(owned.size() == 1);
    CHECK(geometry.use_count() <= initialOwners + 3);
    const auto &legacy = source.getTile(12, 910, 1473).getFeatures();
    REQUIRE(legacy.size() == 1);
    CHECK(legacy.front()->featureContext == owned.front()->featureContext);
    CHECK(legacy.front()->coordinates == owned.front()->coordinates);
}

TEST_CASE("Indexed point queries preserve source order and buffered MultiPoints", "[geojson][memory]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto json = nlohmann::json::parse(R"({"type":"FeatureCollection","features":[]})");
    // Deliberately scramble longitude order and include equal longitudes.
    for (size_t i = 0; i < 256; ++i) {
        json["features"].push_back({{"type", "Feature"}, {"id", i},
            {"geometry", {{"type", "Point"}, {"coordinates", {
                double((i * 73) % 128) * 360.0 / 128 - 180,
                double((i * 37) % 128) * 160.0 / 128 - 80}}}}});
    }
    json["features"].push_back(nlohmann::json::parse(
        R"({"id":256,"geometry":{"type":"MultiPoint","coordinates":[[-170,45],[0,45],[170,45]]}})"));
    json["features"].push_back(nlohmann::json::parse(
        R"({"id":257,"geometry":{"type":"MultiPoint","coordinates":[]}})"));
    Options options;
    options.maxZoom = 4;
    options.buffer = GENERATE(0, 64, 1024);
    const auto data = GeoJsonParser::getGeoJson(json, *strings);
    GeoJSONVT source(data, strings, options);
    const double infinity = std::numeric_limits<double>::infinity();
    for (uint8_t z = 1; z <= options.maxZoom; ++z) {
        const uint32_t scale = 1u << z;
        const double buffer = double(options.buffer) / options.extent;
        for (uint32_t x = 0; x < scale; ++x) {
            for (uint32_t y = 0; y < scale; ++y) {
                CAPTURE(z, x, y, options.buffer);
                // Compare the index against the previous full-source clipping path.
                auto expected = clip<0>(data->geometries, (x - buffer) / scale,
                    (x + 1 + buffer) / scale, -infinity, infinity);
                expected = clip<1>(expected, (y - buffer) / scale,
                    (y + 1 + buffer) / scale, -infinity, infinity);
                InternalTile tile(expected, z, x, y, options.extent,
                    z == options.maxZoom ? 0 : options.tolerance / (scale * options.extent));
                const auto &rendered = tile.computeTile().getFeatures();
                const auto actual = source.getTileFeatures(z, x, y);
                REQUIRE(actual.size() == rendered.size());
                for (size_t i = 0; i < actual.size(); ++i) {
                    CHECK(actual[i]->featureContext == rendered[i]->featureContext);
                    CHECK(actual[i]->coordinates == rendered[i]->coordinates);
                }
            }
        }
    }
    source.reload(GeoJsonParser::getGeoJsonFromString(
        R"({"type":"FeatureCollection","features":[]})", *strings));
    CHECK(source.getTileFeatures(1, 0, 0).empty());
    source.reload(GeoJsonParser::getGeoJsonFromString(
        R"({"type":"Feature","id":999,"geometry":{"type":"Point","coordinates":[90,45]}})", *strings));
    const auto reloaded = source.getTileFeatures(1, 1, 0);
    REQUIRE(reloaded.size() == 1);
    CHECK(reloaded.front()->featureContext->identifier == 999);
}
