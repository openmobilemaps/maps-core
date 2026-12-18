#include "GeobufParser.h"
#include "GeoJsonParser.h"
#include "GeoJsonVTFactory.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "Tiled2dMapVectorLayer.h"
#include "LineVectorLayerDescription.h"
#include "helper/TestData.h"
#include "helper/LoadingTestLoader.h"
#include "helper/TestLocalDataProvider.h"
#include "helper/TestScheduler.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <protozero/pbf_writer.hpp>
#include <cstdlib>
#include <fstream>

namespace {
std::string fixture(const std::string &name) { return TestData::readFileToString(("geobuf/" + name).c_str()); }
auto strings() { return std::make_shared<StringInterner>(ValueKeys::newStringInterner()); }
std::string geometryMessage(uint32_t type, const std::vector<int64_t> &coordinates, const std::vector<uint32_t> &lengths = {}) {
    std::string data;
    protozero::pbf_writer writer(data);
    writer.add_uint32(1, type);
    if (!lengths.empty()) writer.add_packed_uint32(2, lengths.begin(), lengths.end());
    writer.add_packed_sint64(3, coordinates.begin(), coordinates.end());
    return data;
}
std::string document(const std::string &geometry, uint32_t dimensions = 2) {
    std::string data;
    protozero::pbf_writer writer(data);
    writer.add_message(6, geometry);
    writer.add_uint32(2, dimensions); // Metadata after the payload is legal protobuf.
    return data;
}
void equalGeometry(const GeoJsonGeometry &actual, const GeoJsonGeometry &expected) {
    REQUIRE(actual.coordinates.size() == expected.coordinates.size());
    REQUIRE(actual.holes.size() == expected.holes.size());
    auto equalLine = [](const auto &a, const auto &b) {
        REQUIRE(a.size() == b.size());
        for (size_t i = 0; i < a.size(); ++i) {
            CHECK(a[i].x == Catch::Approx(b[i].x).margin(1e-6));
            CHECK(a[i].y == Catch::Approx(b[i].y).margin(1e-6));
            CHECK(a[i].z == b[i].z);
        }
    };
    for (size_t i = 0; i < actual.coordinates.size(); ++i) equalLine(actual.coordinates[i], expected.coordinates[i]);
    for (size_t i = 0; i < actual.holes.size(); ++i) {
        REQUIRE(actual.holes[i].size() == expected.holes[i].size());
        for (size_t j = 0; j < actual.holes[i].size(); ++j) equalLine(actual.holes[i][j], expected.holes[i][j]);
    }
    CHECK(actual.featureContext->geomType == expected.featureContext->geomType);
    REQUIRE(actual.featureContext->propertiesMap.size() == expected.featureContext->propertiesMap.size());
    for (const auto &[key, value] : expected.featureContext->propertiesMap) {
        auto it = std::find_if(actual.featureContext->propertiesMap.begin(), actual.featureContext->propertiesMap.end(),
                               [&](const auto &p) { return p.first == key; });
        REQUIRE(it != actual.featureContext->propertiesMap.end());
        CHECK(it->second == value);
    }
}
}

TEST_CASE("Geobuf reference encoder matches GeoJSON geometry and properties", "[geobuf]") {
    const auto name = GENERATE("all-types", "point", "three-dimensions", "empty", "line");
    auto table = strings();
    const auto actual = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{fixture(std::string(name) + ".pbf")}), *table);
    const auto expected = GeoJsonParser::getGeoJsonFromString(fixture(std::string(name) + ".json"), *table);
    REQUIRE(actual->geometries.size() == expected->geometries.size());
    CHECK(actual->hasOnlyPoints == expected->hasOnlyPoints);
    for (size_t i = 0; i < actual->geometries.size(); ++i) {
        equalGeometry(*actual->geometries[i], *expected->geometries[i]);
        if (std::string(name) != "point") CHECK(actual->geometries[i]->featureContext->identifier == expected->geometries[i]->featureContext->identifier);
    }
}

TEST_CASE("Geobuf skips null collection geometries", "[geobuf]") {
    auto table = strings();
    const auto result = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{fixture("null-geometry.pbf")}), *table);
    REQUIRE(result->geometries.size() == 1);
    CHECK(result->hasOnlyPoints);
}

TEST_CASE("Geobuf retains valid collection features beside invalid features", "[geobuf]") {
    const auto invalidGeometry = GENERATE(geometryMessage(6, {}), geometryMessage(0, {1}), std::string("\x08\x80", 2));
    std::string collection;
    protozero::pbf_writer writer(collection);
    for (const auto &geometry : {geometryMessage(0, {7000000, 46000000}), invalidGeometry,
                                 geometryMessage(0, {8000000, 47000000})}) {
        std::string feature;
        protozero::pbf_writer(feature).add_message(1, geometry);
        writer.add_message(1, feature);
    }
    std::string data;
    protozero::pbf_writer(data).add_message(4, collection);
    auto table = strings();
    const auto result = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{data}), *table);
    REQUIRE(result->geometries.size() == 2);
    CHECK(result->geometries[0]->coordinates[0][0].x == Catch::Approx(7));
    CHECK(result->geometries[1]->coordinates[0][0].x == Catch::Approx(8));
    CHECK(result->hasOnlyPoints);
}

TEST_CASE("Geobuf rejects corrupt collection message boundaries", "[geobuf]") {
    auto table = strings();
    std::string collection;
    protozero::pbf_writer(collection).add_message(1, std::string("\x0a\x02\x08\x06", 4));
    collection.append("\x0a\x7f", 2); // Feature declares more bytes than remain in the collection.
    std::string data;
    protozero::pbf_writer(data).add_message(4, collection);
    CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{data}), *table));
}

TEST_CASE("Geobuf accepts arbitrary metadata order and split coordinate fields", "[geobuf]") {
    auto table = strings();
    auto geometry = geometryMessage(2, {7000000, 46000000});
    protozero::pbf_writer writer(geometry);
    const std::vector<int64_t> rest{1000000, 1000000};
    writer.add_packed_sint64(3, rest.begin(), rest.end());
    const auto result = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{document(geometry)}), *table);
    REQUIRE(result->geometries[0]->coordinates[0].size() == 2);
    CHECK(result->geometries[0]->coordinates[0][1].x == Catch::Approx(8));
    CHECK(result->geometries[0]->coordinates[0][1].y == Catch::Approx(47));
}

TEST_CASE("Geobuf requires packed repeated numeric fields", "[geobuf]") {
    const auto field = GENERATE(2, 3, 14);
    const auto encoding = GENERATE(0, 1, 2);
    std::string geometry;
    protozero::pbf_writer writer(geometry);
    writer.add_uint32(1, 3);
    const std::vector<uint32_t> lengths{1, 1};
    const std::vector<int64_t> coordinates{7000000, 46000000, 8000000, 47000000};
    for (size_t i = 0; i < lengths.size(); ++i) {
        if (field == 2 && (encoding == 1 || (encoding == 2 && i == 0))) writer.add_uint32(2, lengths[i]);
        else writer.add_packed_uint32(2, lengths.begin() + i, lengths.begin() + i + 1);
    }
    for (size_t i = 0; i < coordinates.size(); ++i) {
        if (field == 3 && (encoding == 1 || (encoding == 2 && i % 2 == 0))) writer.add_sint64(3, coordinates[i]);
        else writer.add_packed_sint64(3, coordinates.begin() + i, coordinates.begin() + i + 1);
    }
    std::string feature, value;
    protozero::pbf_writer(value).add_string(1, "route");
    protozero::pbf_writer featureWriter(feature);
    featureWriter.add_message(1, geometry);
    featureWriter.add_message(13, value);
    const std::vector<uint32_t> indexes{0, 0};
    for (size_t i = 0; i < indexes.size(); ++i) {
        if (field == 14 && (encoding == 1 || (encoding == 2 && i == 0))) featureWriter.add_uint32(14, indexes[i]);
        else featureWriter.add_packed_uint32(14, indexes.begin() + i, indexes.begin() + i + 1);
    }
    std::string data;
    protozero::pbf_writer root(data);
    root.add_string(1, "name");
    root.add_message(5, feature);
    auto table = strings();
    if (encoding != 0) {
        CHECK_THROWS_WITH(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{data}), *table),
                          "Invalid Geobuf: unexpected wire type");
        return;
    }
    const auto actual = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{data}), *table);
    const auto expected = GeoJsonParser::getGeoJsonFromString(
        R"({"type":"Feature","properties":{"name":"route"},"geometry":{"type":"MultiLineString","coordinates":[[[7,46]],[[8,47]]]}})", *table);
    REQUIRE(actual->geometries.size() == 1);
    equalGeometry(*actual->geometries.front(), *expected->geometries.front());
}

TEST_CASE("Geobuf resolves properties after reading all feature fields", "[geobuf]") {
    const bool propertiesFirst = GENERATE(false, true);
    const bool splitPair = GENERATE(false, true);
    std::string feature;
    protozero::pbf_writer writer(feature);
    writer.add_message(1, geometryMessage(0, {7000000, 46000000}));
    auto addProperties = [&] {
        const std::vector<uint32_t> indexes{0, 0, 1, 1};
        const auto split = indexes.begin() + (splitPair ? 1 : 2);
        writer.add_packed_uint32(14, indexes.begin(), split);
        writer.add_packed_uint32(14, split, indexes.end());
    };
    if (propertiesFirst) addProperties();
    for (const auto &text : {"first", "second"}) {
        std::string value;
        protozero::pbf_writer(value).add_string(1, text);
        writer.add_message(13, value);
    }
    if (!propertiesFirst) addProperties();
    std::string data;
    protozero::pbf_writer root(data);
    root.add_string(1, "a");
    root.add_string(1, "b");
    root.add_message(5, feature);
    auto table = strings();
    const auto actual = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{data}), *table);
    const auto expected = GeoJsonParser::getGeoJsonFromString(
        R"({"type":"Feature","properties":{"a":"first","b":"second"},"geometry":{"type":"Point","coordinates":[7,46]}})", *table);
    REQUIRE(actual->geometries.size() == 1);
    equalGeometry(*actual->geometries.front(), *expected->geometries.front());
}

TEST_CASE("Geobuf consumes extra coordinate dimensions and retains XY", "[geobuf]") {
    const uint32_t dimensions = GENERATE(4u, 8u);
    std::vector<int64_t> coordinates;
    for (const auto &xy : {std::vector<int64_t>{7000000, 46000000}, std::vector<int64_t>{1000000, 1000000}}) {
        coordinates.insert(coordinates.end(), xy.begin(), xy.end());
        for (uint32_t d = 2; d < dimensions; ++d) coordinates.push_back(100 + d);
    }
    auto table = strings();
    const auto actual = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{document(geometryMessage(2, coordinates), dimensions)}), *table);
    const auto expected = GeoJsonParser::getGeoJsonFromString(
        R"({"type":"LineString","coordinates":[[7,46,102,103],[8,47,204,206]]})", *table);
    REQUIRE(actual->geometries.size() == 1);
    equalGeometry(*actual->geometries.front(), *expected->geometries.front());
    const auto empty = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{document(geometryMessage(2, {}), dimensions)}), *table);
    CHECK(empty->geometries.front()->coordinates.front().empty());
}

TEST_CASE("Geobuf accepts reference encoded empty geometries with zero dimensions", "[geobuf]") {
    // geobuf 4.0.0 emits dimensions=0 when no coordinates occur in the document.
    const auto data = GENERATE(
        std::string("\x10\x00\x18\x00\x32\x02\x08\x01", 8), // MultiPoint
        std::string("\x10\x00\x18\x00\x32\x02\x08\x02", 8), // LineString
        std::string("\x10\x00\x18\x00\x32\x02\x08\x03", 8), // MultiLineString
        std::string("\x10\x00\x18\x00\x32\x02\x08\x04", 8), // Polygon
        std::string("\x10\x00\x18\x00\x32\x05\x08\x05\x12\x01\x00", 11)); // MultiPolygon
    auto table = strings();
    const auto result = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{data}), *table);
    REQUIRE(result->geometries.size() == 1);
    for (const auto &line : result->geometries.front()->coordinates) CHECK(line.empty());
    for (const auto &polygon : result->geometries.front()->holes) {
        for (const auto &ring : polygon) CHECK(ring.empty());
    }
}

TEST_CASE("Geobuf rejects malformed coordinate structure safely", "[geobuf]") {
    auto table = strings();
    const auto malformed = GENERATE(
        document(geometryMessage(7, {})),
        document(geometryMessage(6, {})),
        document(geometryMessage(0, {1})),
        document(geometryMessage(0, {1, 2, 3, 4})),
        document(geometryMessage(2, {1, 2, 3})),
        document(geometryMessage(3, {1, 2}, {1000000000})),
        document(geometryMessage(5, {1, 2}, {1, 2, 1})),
        document(geometryMessage(5, {}, {0, 1})),
        document(geometryMessage(2, {INT64_MAX, 0, 1, 0})),
        document(geometryMessage(2, {INT64_MIN, 0, -1, 0})),
        document(geometryMessage(0, {1, 2}), 0),
        document(geometryMessage(0, {}), 0),
        document(geometryMessage(2, {}, {1}), 0),
        document(geometryMessage(3, {}, {1}), 0),
        document(geometryMessage(2, {}), 1),
        document(geometryMessage(0, {1, 2}), 4),
        document(geometryMessage(2, {1, 2}), UINT32_MAX),
        std::string("\x32\xff", 2),
        std::string("\x30\x01", 2),
        std::string());
    CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{malformed}), *table));
}

TEST_CASE("Geobuf rejects truncated reference messages", "[geobuf]") {
    auto table = strings();
    const auto input = fixture("all-types.pbf");
    for (size_t i = 0; i < input.size(); ++i) {
        CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{std::string_view(input).substr(0, i)}), *table));
    }
}

TEST_CASE("Geobuf style sources load tile reload and retain line effects", "[geobuf]") {
    auto table = strings();
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [](const auto &) {
        return DataLoaderResult{djinni::DataRef(fixture("line.pbf")), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr};
    };
    const auto style = R"({"version":8,"sources":{"route":{"type":"geobuf","data":"https://example.test/{key}.pbf","lineMetrics":true}},"layers":[{"id":"route","type":"line","source":"route","paint":{"line-gradient":["interpolate",["linear"],["line-progress"],0,"red",1,"blue"],"line-trim-offset":[0.1,0.9]}}]})";
    const bool local = GENERATE(false, true);
    auto provider = local ? std::make_shared<TestLocalDataProvider>(std::unordered_map<std::string, std::string>{{"route", "../geobuf/line.pbf"}}) : nullptr;
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", style, provider, {loader}, table, {{"key", "line"}});
    REQUIRE(result.mapDescription);
    const auto source = result.mapDescription->geoJsonSources.at("route");
    REQUIRE(source->isLoaded());
    if (local) CHECK(loader->requests.empty());
    else CHECK(loader->requests.front() == "https://example.test/line.pbf");
    REQUIRE(source->getTile(0, 0, 0).getFeatures().size() == 1);
    const auto feature = source->getTile(0, 0, 0).getFeatures().front();
    CHECK(feature->featureContext->identifier == 42);
    REQUIRE_FALSE(feature->lineProgress.empty());
    CHECK(feature->lineProgress.front().front() == 0);
    CHECK(feature->lineProgress.front().back() == 1);
    const auto layer = std::dynamic_pointer_cast<LineVectorLayerDescription>(result.mapDescription->layers.front());
    REQUIRE(layer);
    REQUIRE(layer->style.lineGradient);
    REQUIRE(layer->style.lineTrimOffsetEvaluator.getValue());
    source->reload({loader});
    CHECK(source->isLoaded());
    CHECK(source->getTile(0, 0, 0).getFeatures().front()->featureContext->identifier == 42);
}

TEST_CASE("Geobuf and GeoJSON parse failures resolve existing and future waiters", "[geobuf]") {
    auto table = strings();
    djinni::Promise<DataLoaderResult> pending;
    struct DeferredLoader : LoadingTestLoader {
        djinni::Future<DataLoaderResult> future;
        explicit DeferredLoader(djinni::Future<DataLoaderResult> future) : future(std::move(future)) {}
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &, const std::optional<std::string> &) override { return std::move(future); }
    };
    auto deferred = std::make_shared<DeferredLoader>(pending.getFuture());
    Options options;
    options.dataFormat = GENERATE(GeoDataFormat::Geobuf, GeoDataFormat::GeoJson);
    auto source = std::make_shared<GeoJSONVT>("bad", "bad.pbf", std::vector<std::shared_ptr<LoaderInterface>>{deferred}, nullptr, table, options);
    struct Delegate : ActorObject, GeoJSONTileDelegate {
        virtual ~Delegate() = default;
        int loaded = 0, failed = 0;
        void didLoad(uint8_t) override { ++loaded; }
        void failedToLoad() override { ++failed; }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    Actor<Delegate> delegate(std::make_shared<Mailbox>(scheduler));
    source->setDelegate(delegate.weakActor<GeoJSONTileDelegate>());
    source->load(false);
    auto promise = std::make_shared<djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
    auto future = promise->getFuture();
    source->waitIfNotLoaded(promise);
    pending.setValue({djinni::DataRef(std::string("invalid")), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
    CHECK_FALSE(source->isLoaded());
    // A callback flag avoids letting a regression block this test on Future::get().
    bool resolved = false;
    future.then([&](auto ready) { resolved = true; CHECK(ready.get()->status == LoaderStatus::ERROR_OTHER); });
    CHECK(resolved);
    auto later = std::make_shared<djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
    bool laterResolved = false;
    later->getFuture().then([&](auto ready) { laterResolved = true; CHECK(ready.get()->status == LoaderStatus::ERROR_OTHER); });
    source->waitIfNotLoaded(later);
    CHECK(laterResolved);
    scheduler->drain();
    CHECK(delegate.unsafe()->loaded == 0);
    CHECK(delegate.unsafe()->failed == 1);
    Actor<Delegate> lateDelegate(std::make_shared<Mailbox>(scheduler));
    source->setDelegate(lateDelegate.weakActor<GeoJSONTileDelegate>());
    scheduler->drain();
    CHECK(lateDelegate.unsafe()->loaded == 0);
    CHECK(lateDelegate.unsafe()->failed == 1);
}

TEST_CASE("Geobuf decoding and initial tiling performance", "[.][geobuf-benchmark]") {
    const char *directory = std::getenv("GEOBUF_BENCHMARK_DIR");
    REQUIRE(directory);
    const std::string name = GENERATE("points", "lines", "polygons");
    auto read = [&](const char *extension) {
        std::ifstream file(std::string(directory) + "/" + name + extension, std::ios::binary);
        REQUIRE(file.good());
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto json = read(".json"), binary = read(".pbf");
    auto table = strings();
    auto expected = GeoJsonParser::getGeoJsonFromString(json, *table);
    auto actual = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{binary}), *table);
    REQUIRE(actual->geometries.size() == expected->geometries.size());
    for (size_t i = 0; i < actual->geometries.size(); ++i) equalGeometry(*actual->geometries[i], *expected->geometries[i]);
    std::cout << name << ": GeoJSON " << json.size() << " bytes; Geobuf " << binary.size() << " bytes\n";
    BENCHMARK(name + " GeoJSON decode") { return GeoJsonParser::getGeoJsonFromString(json, *table); };
    BENCHMARK(name + " Geobuf decode") { return GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{binary}), *table); };
    BENCHMARK(name + " GeoJSON decode + tile index") {
        return GeoJsonVTFactory::getGeoJsonVt(GeoJsonParser::getGeoJsonFromString(json, *table), table);
    };
    BENCHMARK(name + " Geobuf decode + tile index") {
        return GeoJsonVTFactory::getGeoJsonVt(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{binary}), *table), table);
    };
}

TEST_CASE("Geobuf mutation corpus terminates without unsafe reads", "[geobuf]") {
    auto table = strings();
    const auto input = fixture("line.pbf");
    for (size_t i = 0; i < input.size(); ++i) {
        for (unsigned value = 0; value <= 255; ++value) {
            auto mutated = input;
            mutated[i] = static_cast<char>(value);
            try {
                auto decoded = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{mutated}), *table);
                CHECK(decoded != nullptr);
            } catch (const std::exception &) {
                // Both valid altered messages and explicit parse errors are acceptable.
            }
        }
    }
}

TEST_CASE("Geobuf rejects property index errors and accepts precise integer bounds", "[geobuf]") {
    auto table = strings();
    auto makeFeature = [&](const std::vector<uint32_t> &indexes, uint64_t number = 42, bool negative = false) {
        std::string value;
        protozero::pbf_writer valueWriter(value);
        valueWriter.add_uint64(negative ? 4 : 3, number);
        std::string feature;
        protozero::pbf_writer featureWriter(feature);
        featureWriter.add_message(1, geometryMessage(0, {7000000, 46000000}));
        featureWriter.add_message(13, value);
        featureWriter.add_packed_uint32(14, indexes.begin(), indexes.end());
        std::string data;
        protozero::pbf_writer dataWriter(data);
        dataWriter.add_message(5, feature);
        dataWriter.add_string(1, "value");
        return data;
    };
    CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{makeFeature({0})}), *table));
    CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{makeFeature({1, 0})}), *table));
    CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{makeFeature({0, 1})}), *table));
    CHECK_THROWS(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{makeFeature({0, 0}, UINT64_MAX)}), *table));
    const auto minimum = GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{makeFeature({0, 0}, uint64_t(INT64_MAX) + 1, true)}), *table);
    CHECK(std::get<int64_t>(minimum->geometries[0]->featureContext->propertiesMap[0].second) == INT64_MIN);
}

TEST_CASE("Geobuf local fallback keeps waiters pending until remote decoding finishes", "[geobuf]") {
    struct DeferredLoader : LoadingTestLoader {
        djinni::Promise<DataLoaderResult> pending;
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &, const std::optional<std::string> &) override {
            return pending.getFuture();
        }
    };
    struct DeferredLocal : TestLocalDataProvider {
        djinni::Promise<DataLoaderResult> pending;
        DeferredLocal() : TestLocalDataProvider({}) {}
        djinni::Future<DataLoaderResult> loadGeojson(const std::string &, const std::string &) override {
            return pending.getFuture();
        }
    };
    auto table = strings();
    auto loader = std::make_shared<DeferredLoader>();
    auto local = std::make_shared<DeferredLocal>();
    Options options;
    options.dataFormat = GeoDataFormat::Geobuf;
    auto source = std::make_shared<GeoJSONVT>("line", "line.pbf", std::vector<std::shared_ptr<LoaderInterface>>{loader}, local, table, options);
    source->load();
    auto promise = std::make_shared<djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
    bool resolved = false;
    promise->getFuture().then([&](auto ready) { resolved = true; CHECK(ready.get()->status == LoaderStatus::OK); });
    source->waitIfNotLoaded(promise);
    local->pending.setValue({std::nullopt, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr});
    CHECK_FALSE(resolved);
    loader->pending.setValue({djinni::DataRef(fixture("line.pbf")), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
    CHECK(resolved);
    CHECK(source->isLoaded());
}

TEST_CASE("Geobuf sources reject inline JSON data", "[geobuf]") {
    const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", R"({"version":8,"sources":{"source":{"type":"geobuf","data":{"type":"Point","coordinates":[7,46]}}},"layers":[]})",
        nullptr, {}, strings(), {});
    CHECK_FALSE(result.mapDescription);
}

namespace {
class GeobufReloadLayer : public Tiled2dMapVectorLayer {
public:
    using Tiled2dMapVectorLayer::Tiled2dMapVectorLayer;
    using Tiled2dMapVectorLayer::setMapDescription;
    void finishStyleLoading() { didLoadStyleJson(std::nullopt); }
    auto strings() const { return stringTable; }
};
}

TEST_CASE("Binary local reload replaces GeoJSON and Geobuf source geometry", "[geobuf][geobuf-reload]") {
    const std::string type = GENERATE("geojson", "geobuf");
    const bool beforeStyle = GENERATE(false, true);
    auto layer = std::make_shared<GeobufReloadLayer>("test", std::optional<std::string>("style.json"),
        std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    auto table = layer->strings();
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [](const auto &) {
        return DataLoaderResult{djinni::DataRef(fixture("point.pbf")), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr};
    };
    const auto style = nlohmann::json{{"version", 8}, {"sources", {{"data", {
        {"type", type}, {"data", type == "geobuf" ? nlohmann::json("test://point.pbf") : nlohmann::json::parse(fixture("point.json"))}
    }}}}, {"layers", nlohmann::json::array()}};
    auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", style.dump(), nullptr, {loader}, table, {});
    REQUIRE(parsed.mapDescription);
    auto source = parsed.mapDescription->geoJsonSources.at("data");
    std::shared_ptr<Tiled2dMapVectorLayerInterface> api = layer;
    if (beforeStyle) api->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf")));
    layer->setMapDescription(parsed.mapDescription);
    layer->finishStyleLoading();
    if (!beforeStyle) api->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf")));

    const auto &line = source->getTile(0, 0, 0).getFeatures();
    REQUIRE(line.size() == 1);
    CHECK(line.front()->featureContext->identifier == 42);
    CHECK(line.front()->featureContext->geomType == vtzero::GeomType::LINESTRING);
    CHECK(std::get<std::string>(line.front()->featureContext->propertiesMap.front().second) == "route");

    for (const auto &name : {"all-types", "point", "empty"}) {
        auto expected = GeoJsonVTFactory::getGeoJsonVt(GeobufParser::getGeoJson(std::as_bytes(std::span<const char>{fixture(std::string(name) + ".pbf")}), *table), table);
        api->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture(std::string(name) + ".pbf")));
        const auto &actualFeatures = source->getTile(0, 0, 0).getFeatures();
        const auto &expectedFeatures = expected->getTile(0, 0, 0).getFeatures();
        REQUIRE(actualFeatures.size() == expectedFeatures.size());
        for (size_t i = 0; i < actualFeatures.size(); ++i) equalGeometry(*actualFeatures[i], *expectedFeatures[i]);
    }
    api->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf")));
    auto preserved = source->getTile(0, 0, 0).getFeatures().front();
    for (const auto &invalid : {std::string(), std::string("invalid"), fixture("line.pbf").substr(0, 12)}) {
        // The pinned Djinni string constructor calls memcpy on a null destination for empty input.
        const auto data = invalid.empty() ? djinni::DataRef(0) : djinni::DataRef(invalid);
        REQUIRE_NOTHROW(api->reloadLocalGeobufDataSource("data", data));
        REQUIRE(source->getTile(0, 0, 0).getFeatures().size() == 1);
        CHECK(source->getTile(0, 0, 0).getFeatures().front() == preserved);
    }
    REQUIRE_NOTHROW(api->reloadLocalGeobufDataSource("missing", djinni::DataRef(fixture("line.pbf"))));
    CHECK_FALSE(parsed.mapDescription->geoJsonSources.contains("missing"));
    api->reloadLocalDataSource("data", fixture("point.json"));
    CHECK(source->getTile(0, 0, 0).getFeatures().front()->featureContext->geomType == vtzero::GeomType::POINT);
}

TEST_CASE("Local reload before style loading keeps the latest update across formats", "[geobuf][geobuf-reload]") {
    const bool binaryLast = GENERATE(false, true);
    auto layer = std::make_shared<GeobufReloadLayer>("test", std::optional<std::string>("style.json"),
        std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    auto binary = [&] { layer->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf"))); };
    auto json = [&] { layer->reloadLocalDataSource("data", fixture("point.json")); };
    if (binaryLast) { json(); binary(); }
    else { binary(); json(); }
    const auto style = R"({"version":8,"sources":{"data":{"type":"geojson","data":{"type":"FeatureCollection","features":[]}}},"layers":[]})";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", style, nullptr, {}, layer->strings(), {});
    REQUIRE(parsed.mapDescription);
    layer->setMapDescription(parsed.mapDescription);
    layer->finishStyleLoading();
    const auto source = parsed.mapDescription->geoJsonSources.at("data");
    REQUIRE(source->getTile(0, 0, 0).getFeatures().size() == 1);
    CHECK(source->getTile(0, 0, 0).getFeatures().front()->featureContext->geomType ==
          (binaryLast ? vtzero::GeomType::LINESTRING : vtzero::GeomType::POINT));
}

TEST_CASE("Binary local reload completes pending sources and rejects stale responses", "[geobuf][geobuf-reload]") {
    struct DeferredLoader : LoadingTestLoader {
        djinni::Promise<DataLoaderResult> pending;
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &, const std::optional<std::string> &) override {
            return pending.getFuture();
        }
    };
    auto layer = std::make_shared<GeobufReloadLayer>("test", std::optional<std::string>("style.json"),
        std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    auto loader = std::make_shared<DeferredLoader>();
    const auto style = R"({"version":8,"sources":{"data":{"type":"geobuf","data":"test://data.pbf"}},"layers":[]})";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", style, nullptr, {loader}, layer->strings(), {});
    REQUIRE(parsed.mapDescription);
    auto source = parsed.mapDescription->geoJsonSources.at("data");
    layer->setMapDescription(parsed.mapDescription);
    layer->finishStyleLoading();
    REQUIRE_FALSE(source->isLoaded());
    auto promise = std::make_shared<djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
    bool resolved = false;
    promise->getFuture().then([&](auto ready) { resolved = true; CHECK(ready.get()->status == LoaderStatus::OK); });
    source->waitIfNotLoaded(promise);
    layer->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf")));
    CHECK(resolved);
    CHECK(source->isLoaded());
    const auto stale = GENERATE(0, 1, 2);
    loader->pending.setValue(stale == 0
        ? DataLoaderResult{djinni::DataRef(fixture("point.pbf")), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr}
        : stale == 1 ? DataLoaderResult{djinni::DataRef(std::string("invalid")), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr}
                     : DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_NETWORK, std::nullopt, nullptr});
    CHECK(source->isLoaded());
    REQUIRE(source->getTile(0, 0, 0).getFeatures().size() == 1);
    CHECK(source->getTile(0, 0, 0).getFeatures().front()->featureContext->identifier == 42);
}

TEST_CASE("Binary local reload recovers sources after a loading failure", "[geobuf][geobuf-reload]") {
    auto layer = std::make_shared<GeobufReloadLayer>("test", std::optional<std::string>("style.json"),
        std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    auto loader = std::make_shared<LoadingTestLoader>();
    const auto style = R"({"version":8,"sources":{"data":{"type":"geobuf","data":"test://data.pbf"}},"layers":[]})";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", style, nullptr, {loader}, layer->strings(), {});
    REQUIRE(parsed.mapDescription);
    auto source = parsed.mapDescription->geoJsonSources.at("data");
    REQUIRE_FALSE(source->isLoaded());
    const bool beforeStyle = GENERATE(false, true);
    if (beforeStyle) layer->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf")));
    layer->setMapDescription(parsed.mapDescription);
    layer->finishStyleLoading();
    if (!beforeStyle) layer->reloadLocalGeobufDataSource("data", djinni::DataRef(fixture("line.pbf")));
    CHECK(source->isLoaded());
    CHECK(source->getTile(0, 0, 0).getFeatures().front()->featureContext->identifier == 42);
}
