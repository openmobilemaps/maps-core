#include "MapCameraListenerInterface.h"
#include "Camera3dConfig.h"
#include "MapCameraInterface.h"
#include "Camera3dConfigFactory.h"
#include "MapCamera3dInterface.h"
#include <catch2/catch_approx.hpp>
#include <cmath>
#include "helper/LoadingLockProbeManager.h"
#include "Tiled2dMapVectorLayer.h"
#include "Tiled2dMapVectorSource.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "MapScene.h"
#include "MapCallbackInterface.h"
#include "MapReadyCallbackInterface.h"
#include "DataLoaderResultFutureInterface.h"
#include "MapTerrain.h"
#include "Tiled2dMapVectorSourceVectorTileDataManager.h"
#include "Tiled2dMapVectorSourceRasterTileDataManager.h"
#include "Tiled2dMapVectorRasterTile.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "CoordinateSystemFactory.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/LoadingTestLoader.h"
#include "helper/LoadingTestScheduler.h"
#include "helper/LoadingErrors.h"
#include "helper/LoadingStates.h"
#include "helper/LoadingProvider.h"
#include "helper/LoadingNetworkMonitor.h"
#include "helper/CountingReloadLayer.h"
#include "helper/LoadingLayerTestAccess.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace {
const std::string styleUrl = "https://example.test/style.json";
const std::string tileJsonUrl = "https://example.test/tiles.json";
const std::string emptyStyle = R"({"version":8,"sources":{},"layers":[],"metadata":{"loaded":true}})";

DataLoaderResult data(const std::string &body) {
    return {djinni::DataRef(std::vector<uint8_t>(body.begin(), body.end())), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr};
}

std::shared_ptr<MapScene> loadingMap(const std::shared_ptr<TestScheduler> &scheduler) {
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    return std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
}

auto parse(const std::string &style, const std::vector<std::shared_ptr<LoaderInterface>> &loaders = {}) {
    return Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", style, nullptr, loaders, std::make_shared<StringInterner>(ValueKeys::newStringInterner()), {});
}

std::string sourceStyle(const std::string &type) {
    return R"({"version":8,"sources":{"source":{"type":")" + type +
           R"(","url":")" + tileJsonUrl + R"("}},"layers":[]})";
}

auto remoteLayer(const std::shared_ptr<LoadingTestLoader> &loader) {
    return std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(
        Tiled2dMapVectorLayerInterface::createFromStyleJson("test", styleUrl, {loader}, nullptr));
}
}

TEST_CASE("A vector terrain source applies to an independent vector overlay", "[map-terrain][vector-loading]") {
    struct Layer final : Tiled2dMapVectorLayer {
        using Tiled2dMapVectorLayer::Tiled2dMapVectorLayer;
        using Tiled2dMapVectorLayer::setMapDescription;
        auto commonField() const { return heightField; }
        auto commonProvider() const { return sharedElevationProvider; }
    };
    struct Manager final : Tiled2dMapVectorSourceVectorTileDataManager {
        using Tiled2dMapVectorSourceVectorTileDataManager::Tiled2dMapVectorSourceVectorTileDataManager;
        auto commonField() const { return heightField; }
        auto commonProvider() const { return elevationProvider; }
    };
    const auto terrainStyle = R"({"version":8,"sources":{"dem":{"type":"raster-dem","tiles":["https://example.test/dem/{z}/{x}/{y}.png"],"encoding":"mapbox"}},"terrain":{"source":"dem"},"layers":[]})";
    const auto overlayStyle = R"({"version":8,"sources":{"probe":{"type":"vector","tiles":["https://example.test/vector/{z}/{x}/{y}.pbf"]}},"layers":[{"id":"fill","type":"fill","source":"probe"}]})";
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto makeLayer = [&](const std::string &name, const std::string &style) {
        const auto result = parse(style);
        REQUIRE(result.mapDescription);
        return std::make_shared<Layer>(name, result.mapDescription,
            std::make_shared<StringInterner>(ValueKeys::newStringInterner()),
            std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    };
    auto source = makeLayer("surface", terrainStyle);
    auto overlay = makeLayer("overlay", overlayStyle);
    const bool overlayFirst = GENERATE(false, true);
    if (overlayFirst) {
        map->addLayer(overlay);
        map->addLayer(source);
    } else {
        map->addLayer(source);
        map->addLayer(overlay);
    }
    scheduler->drainUntil(0);
    REQUIRE(source->commonField());
    CHECK(overlay->commonField() == source->commonField());
    CHECK(overlay->commonProvider() == source->commonProvider());

    auto ready = Actor<Tiled2dMapVectorReadyManager>(std::make_shared<Mailbox>(scheduler),
                                                   WeakActor<Tiled2dMapSourceReadyInterface>());
    auto probe = Actor<Manager>(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapVectorLayer>(),
        parse(overlayStyle).mapDescription, nullptr, "probe", WeakActor<Tiled2dMapVectorSource>(), ready, nullptr);
    LoadingLayerTestAccess::setManager(*overlay, probe.strongActor<Tiled2dMapVectorSourceTileDataManager>());
    const auto oldField = source->commonField();
    auto replacement = makeLayer("replacement", terrainStyle);
    map->addLayer(replacement);
    scheduler->drainUntil(0);
    REQUIRE(replacement->commonField() != oldField);
    CHECK(overlay->commonField() == replacement->commonField());
    CHECK(probe.unsafe()->commonField() == replacement->commonField());
    CHECK(probe.unsafe()->commonProvider() == replacement->commonProvider());

    map->removeLayer(source);
    scheduler->drainUntil(0);
    CHECK(overlay->commonField() == replacement->commonField());
    map->removeLayer(replacement);
    scheduler->drainUntil(0);
    CHECK_FALSE(overlay->commonField());
    CHECK_FALSE(overlay->commonProvider());
    CHECK_FALSE(probe.unsafe()->commonField());
    CHECK_FALSE(probe.unsafe()->commonProvider());
    map->addLayer(source);
    scheduler->drainUntil(0);
    REQUIRE(source->commonField());
    CHECK(overlay->commonField() == source->commonField());
    CHECK(probe.unsafe()->commonField() == source->commonField());
    CHECK(probe.unsafe()->commonProvider() == source->commonProvider());
    map->destroy();
}

TEST_CASE("Vector sources publish only their latest complete snapshot", "[vector-loading][vector-notifications]") {
    struct Source final : Tiled2dMapVectorSource {
        using Tiled2dMapVectorSource::Tiled2dMapVectorSource;
        using Tiled2dMapVectorSource::onVisibleTilesChanged;

        Tiled2dMapVersionedTileInfo seed(const Tiled2dMapTileInfo &tile) {
            auto features = std::make_shared<Tiled2dMapVectorTileInfo::FeatureMap::element_type>();
            currentTiles.emplace(tile, TileWrapper<Tiled2dMapVectorTileInfo::FeatureMap>(
                features, {}, PolygonCoord({}, {}), GPCPolygonHolder(), 0, 0.0));
            currentZoomLevelIdentifier = tile.zoomIdentifier;
            return {tile, reinterpret_cast<size_t>(features.get())};
        }
    };
    struct Listener final : ActorObject, Tiled2dMapVectorSourceListener {
        std::vector<std::string> notifications;
        std::unordered_map<std::string, VectorSet<Tiled2dMapVectorTileInfo>> snapshots;
        void onTilesUpdated(const std::string &source, VectorSet<Tiled2dMapVectorTileInfo> tiles) override {
            notifications.push_back(source);
            snapshots.insert_or_assign(source, std::move(tiles));
        }
    };
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto listener = Actor<Listener>(std::make_shared<Mailbox>(scheduler));
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "shared-layer", "tile/{z}/{x}/{y}", std::nullopt,
        Tiled2dMapZoomInfo(1.0, 0, 0, false, false, false, true), std::vector<int>{8, 9});
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto makeSource = [&](const std::string &name) {
        return std::make_shared<Source>(MapConfig(CoordinateSystemFactory::getEpsg3857System()), strings, config,
            CoordinateConversionHelperInterface::independentInstance(), scheduler,
            std::vector<std::shared_ptr<LoaderInterface>>{}, listener.weakActor<Tiled2dMapVectorSourceListener>(),
            std::unordered_set<std::string>{}, name, 62, "shared-layer");
    };
    auto first = makeSource("landcover");
    auto second = makeSource("roads");
    const RectCoord bounds(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0));
    const auto parent = first->seed(Tiled2dMapTileInfo(bounds, 0, 0, 0, 8, 1));
    first->notifyTilesUpdates();
    const auto road = second->seed(Tiled2dMapTileInfo(bounds, 0, 0, 0, 8, 1));
    second->notifyTilesUpdates();
    const auto child = first->seed(Tiled2dMapTileInfo(bounds, 0, 0, 0, 9, 1));
    first->notifyTilesUpdates();
    VisibleTilesLayer selected(0, 0);
    selected.visibleTiles.insert(PrioritizedTiled2dMapTileInfo(child.tileInfo, 0));
    first->onVisibleTilesChanged({selected}, true);
    second->setTilesReady({road});
    scheduler->drainUntil(0);

    CHECK(listener.unsafe()->notifications == std::vector<std::string>{"landcover", "roads"});
    const auto &landcover = listener.unsafe()->snapshots.at("landcover");
    REQUIRE(landcover.size() == 1);
    CHECK(landcover.begin()->tileInfo == child);
    CHECK(landcover.begin()->state == TileState::IN_SETUP);
    const auto &roads = listener.unsafe()->snapshots.at("roads");
    REQUIRE(roads.size() == 1);
    CHECK(roads.begin()->tileInfo == road);
    CHECK(roads.begin()->state == TileState::VISIBLE);

    listener.unsafe()->notifications.clear();
    first->setTilesReady({child});
    scheduler->drainUntil(0);
    CHECK(listener.unsafe()->notifications == std::vector<std::string>{"landcover"});
    CHECK(listener.unsafe()->snapshots.at("landcover").begin()->state == TileState::VISIBLE);

    listener.unsafe()->notifications.clear();
    first->setTilesReady({parent, {Tiled2dMapTileInfo(bounds, 0, 0, 0, 7, 1), 0}});
    scheduler->drainUntil(0);
    CHECK(listener.unsafe()->notifications.empty());
    first->onVisibleTilesChanged({}, false);
    scheduler->drainUntil(0);
    CHECK(listener.unsafe()->notifications == std::vector<std::string>{"landcover"});
    CHECK(listener.unsafe()->snapshots.at("landcover").empty());
    CHECK(listener.unsafe()->snapshots.at("roads").size() == 1);
}

TEST_CASE("Unchanged vector tile snapshots wake map readiness after request completion", "[map-readiness][vector-loading]") {
    struct Layer final : Tiled2dMapVectorLayer {
        using Tiled2dMapVectorLayer::Tiled2dMapVectorLayer;
        auto source() const { return vectorTileSources.at("source"); }
    };
    struct Loader final : LoadingTestLoader {
        std::vector<std::shared_ptr<djinni::Promise<DataLoaderResult>>> pending;
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &, const std::optional<std::string> &) override {
            auto promise = std::make_shared<djinni::Promise<DataLoaderResult>>();
            pending.push_back(promise);
            return promise->getFuture();
        }
    };
    struct Refresh final : DataLoaderResultFutureInterface {
        djinni::Promise<DataLoaderResult> completion;
        djinni::Future<DataLoaderResult> get() override { return completion.getFuture(); }
    };
    struct Frames final : MapCallbackInterface {
        int requests = 0;
        void invalidate() override { ++requests; }
        void onMapResumed() override {}
    };
    struct Ready final : MapReadyCallbackInterface {
        std::vector<LayerReadyState> states;
        void stateDidUpdate(LayerReadyState state) override { states.push_back(state); }
    };
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 62, false);
    auto loader = std::make_shared<Loader>();
    const std::string type = GENERATE("fill", "symbol");
    const auto description = parse(R"({"version":8,"sources":{"source":{"type":"vector","tiles":["https://example.test/{z}/{x}/{y}.pbf"],"minzoom":0,"maxzoom":0}},"layers":[{"id":"content","type":")" + type + R"(","source":"source","source-layer":"empty"}]})").mapDescription;
    REQUIRE(description);
    auto layer = std::make_shared<Layer>("probe", description,
        std::make_shared<StringInterner>(ValueKeys::newStringInterner()),
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, nullptr);
    auto frames = std::make_shared<Frames>();
    auto ready = std::make_shared<Ready>();
    map->setCallbackHandler(frames);
    map->addLayer(layer);
    scheduler->drainUntil(0);
    map->resume();
    scheduler->drainUntil(0);
    map->setReadyStateListener(ready);
    map->prepare();
    scheduler->drainUntil(0);
    REQUIRE(loader->pending.size() == 1);
    REQUIRE(ready->states.back() == LayerReadyState::NOT_READY);

    const bool cachedRefresh = GENERATE(false, true);
    auto refresh = std::make_shared<Refresh>();
    if (cachedRefresh) {
        loader->pending.front()->setValue(DataLoaderResult{djinni::DataRef(std::vector<uint8_t>{}), std::nullopt,
                                                           LoaderStatus::OK, std::nullopt, refresh});
        scheduler->drainUntil(0);
        auto source = layer->source();
        const auto tiles = source.unsafe()->getCurrentTiles();
        REQUIRE(tiles.size() == 1);
        // The decoded tile has no features or graphics; complete its normal ready acknowledgement.
        source.unsafe()->setTilesReady({tiles.begin()->tileInfo});
        scheduler->drainUntil(0);
        map->prepare();
        REQUIRE(ready->states.back() == LayerReadyState::NOT_READY);
    }
    const auto before = layer->source().unsafe()->getCurrentTiles();
    map->resetIsInvalidated();
    const auto previousFrames = frames->requests;
    if (cachedRefresh) {
        refresh->completion.setValue(DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
    } else {
        loader->pending.front()->setValue(DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_404, "missing", nullptr});
    }
    scheduler->drainUntil(0);
    const auto after = layer->source().unsafe()->getCurrentTiles();
    REQUIRE(after.size() == before.size());
    if (!before.empty()) {
        CHECK(*after.begin() == *before.begin());
        CHECK(after.begin()->state == before.begin()->state);
    }
    CHECK(frames->requests > previousFrames);
    map->prepare();
    CHECK(ready->states.back() == (cachedRefresh ? LayerReadyState::READY : LayerReadyState::ERROR));
    if (cachedRefresh) {
        // A frame can run before unchanged manager messages finish draining.
        layer->onTilesUpdated("source", after.copy());
        map->prepare();
        REQUIRE(ready->states.back() == LayerReadyState::NOT_READY);
        map->resetIsInvalidated();
        const auto queuedFrames = frames->requests;
        scheduler->drainUntil(0);
        CHECK(frames->requests > queuedFrames);
        map->prepare();
        CHECK(ready->states.back() == LayerReadyState::READY);
    }
    map->destroy();
}

TEST_CASE("Raster readiness accepts completed empty tiles but waits for tile setup", "[vector-loading][raster]") {
    struct Manager final : Tiled2dMapVectorSourceRasterTileDataManager {
        using Tiled2dMapVectorSourceRasterTileDataManager::Tiled2dMapVectorSourceRasterTileDataManager;
        using Tiled2dMapVectorSourceTileDataManager::tiles;
        using Tiled2dMapVectorSourceTileDataManager::tileStateMap;
        using Tiled2dMapVectorSourceTileDataManager::tilesReady;
    };
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto description = parse(R"({"version":8,"sources":{"source":{"type":"raster","tiles":["tile"]}},"layers":[{"id":"raster","type":"raster","source":"source"}]})").mapDescription;
    REQUIRE(description);
    auto raster = std::dynamic_pointer_cast<RasterVectorLayerDescription>(description->layers.front());
    REQUIRE(raster);
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("source", "tile");
    auto ready = Actor<Tiled2dMapVectorReadyManager>(std::make_shared<Mailbox>(scheduler),
                                                   WeakActor<Tiled2dMapSourceReadyInterface>());
    auto manager = Actor<Manager>(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapVectorLayer>(),
        description, config, raster, WeakActor<Tiled2dMapRasterSource>(), ready, nullptr, 1.0);
    const auto tile = Tiled2dMapVersionedTileInfo(
        Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 0, 1), 1);
    manager.unsafe()->tileStateMap[tile] = TileState::VISIBLE;

    SECTION("a tile whose data has not arrived is not ready") {
        CHECK(manager.unsafe()->isReadyToRenderOffscreen() == LayerReadyState::NOT_READY);
    }
    SECTION("a completed empty response needs no tile actor setup") {
        manager.unsafe()->tiles[tile] = {};
        CHECK(manager.unsafe()->isReadyToRenderOffscreen() == LayerReadyState::READY);
    }
    SECTION("a tile actor still waits for setup") {
        auto actor = Actor<Tiled2dMapVectorRasterTile>(std::make_shared<Mailbox>(scheduler),
            std::weak_ptr<MapInterface>(), std::weak_ptr<Tiled2dMapVectorLayer>(), tile,
            WeakActor<Tiled2dMapVectorLayerTileCallbackInterface>(), raster, config, nullptr);
        manager.unsafe()->tiles[tile].emplace_back(0, "raster", actor.strongActor<Tiled2dMapVectorTile>());
        CHECK(manager.unsafe()->isReadyToRenderOffscreen() == LayerReadyState::NOT_READY);
        manager.unsafe()->tilesReady.insert(tile);
        CHECK(manager.unsafe()->isReadyToRenderOffscreen() == LayerReadyState::READY);
    }
}

TEST_CASE("Invalid style structure becomes a terminal parser error", "[vector-loading]") {
    const auto style = GENERATE(
        "{", "[]", "{}", R"({"sources":{},"layers":{}})",
        R"({"sources":{"s":{}},"layers":[]})",
        R"({"sources":{},"layers":[{}]})",
        R"({"sources":{"s":{"type":"vector","tiles":[]}},"layers":[]})",
        R"({"sources":{"s":{"type":"vector","tiles":[42]}},"layers":[]})",
        R"({"sources":{"s":{"type":"vector","tiles":["url"],"minzoom":"bad"}},"layers":[]})",
        R"({"sources":{"s":{"type":"vector","tiles":["url"],"crs":"unsupported"}},"layers":[]})");
    CAPTURE(style);
    const auto result = parse(style);
    REQUIRE(result.status == LoaderStatus::ERROR_OTHER);
    REQUIRE_FALSE(result.mapDescription);
    REQUIRE_FALSE(result.retryable);
    REQUIRE(result.errorCode);
    REQUIRE_FALSE(result.errorCode->empty());
}

TEST_CASE("All TileJSON paths validate payload and preserve the resource", "[vector-loading]") {
    const auto type = GENERATE("vector", "raster", "raster-dem");
    auto loader = std::make_shared<LoadingTestLoader>();
    SECTION("Missing OK payload") {
        loader->response = [](const auto &) { return DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::OK, "204", nullptr}; };
    }
    SECTION("Empty OK payload") { loader->response = [](const auto &) { return data(""); }; }
    SECTION("Syntax error") { loader->response = [](const auto &) { return data("{"); }; }
    SECTION("Missing tile URLs") { loader->response = [](const auto &) { return data("{}"); }; }
    SECTION("Empty tile URLs") { loader->response = [](const auto &) { return data(R"({"tiles":[]})"); }; }
    SECTION("Wrong tile URL type") { loader->response = [](const auto &) { return data(R"({"tiles":[42]})"); }; }
    const auto result = parse(sourceStyle(type), {loader});
    REQUIRE(result.status == LoaderStatus::ERROR_OTHER);
    REQUIRE(result.errorUrl == tileJsonUrl);
    REQUIRE(result.errorCode);
    REQUIRE(result.errorCode->find("source") != std::string::npos);
    REQUIRE_FALSE(result.retryable);
}

TEST_CASE("Fetch retry classification does not retry invalid content or permanent HTTP errors", "[vector-loading]") {
    const auto status = GENERATE(LoaderStatus::ERROR_NETWORK, LoaderStatus::ERROR_TIMEOUT,
                                 LoaderStatus::ERROR_OTHER, LoaderStatus::ERROR_404, LoaderStatus::NOOP);
    const auto code = GENERATE("", "401", "403", "404", "408", "429", "500", "503");
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [=](const auto &) { return DataLoaderResult{std::nullopt, std::nullopt, status, code, nullptr}; };
    const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromUrl(
        "test", styleUrl, nullptr, {loader}, std::make_shared<StringInterner>(ValueKeys::newStringInterner()), {});
    const std::string codeString(code);
    const bool expected = codeString.empty() ? status == LoaderStatus::ERROR_NETWORK || status == LoaderStatus::ERROR_TIMEOUT
        : codeString == "408" || codeString == "429" || codeString == "500" || codeString == "503";
    CAPTURE(static_cast<int>(status), code);
    REQUIRE(result.retryable == (status != LoaderStatus::NOOP && expected));
    REQUIRE(result.errorUrl == styleUrl);
}

TEST_CASE("Remote empty payload and loader exceptions become errors", "[vector-loading]") {
    auto loader = std::make_shared<LoadingTestLoader>();
    SECTION("HTTP 204") {
        loader->response = [](const auto &) { return DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::OK, "204", nullptr}; };
    }
    SECTION("Loader exception") {
        loader->response = [](const auto &) -> DataLoaderResult { throw std::runtime_error("loader failed"); };
    }
    const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromUrl(
        "test", styleUrl, nullptr, {loader}, std::make_shared<StringInterner>(ValueKeys::newStringInterner()), {});
    REQUIRE(result.status == LoaderStatus::ERROR_OTHER);
    REQUIRE_FALSE(result.retryable);
    REQUIRE(result.errorUrl == styleUrl);
}

TEST_CASE("Style initialization recovers automatically when connectivity returns", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    auto states = std::make_shared<LoadingStates>();
    manager->addErrorListener(errors);
    layer->setErrorManager(manager);
    layer->setReadyStateListener(states);
    REQUIRE(states->states.back() == LayerReadyState::NOT_READY);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(errors->errors.size() == 1);
    REQUIRE(errors->errors.front().isRecoverable);
    REQUIRE(states->states.back() == LayerReadyState::ERROR);

    layer->reloadDataSource("source");
    layer->updateLayerDescription(nullptr);
    layer->updateLayerDescriptions({nullptr});
    layer->performClick(Coord(CoordinateSystemIdentifiers::EPSG4326(), 0, 0, 0));

    for (int i = 0; i < 6; ++i) scheduler->stepUntilNextDelayed();
    REQUIRE(scheduler->retries == std::vector<int64_t>{1000, 2000, 4000, 8000, 16000, 32000, 32000});
    loader->response = [](const auto &) { return data(emptyStyle); };
    scheduler->stepUntilNextDelayed();
    layer->update();
    REQUIRE(layer->getStyleMetadataJson());
    REQUIRE(errors->errors.empty());
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::READY);
    REQUIRE(states->states.back() == LayerReadyState::READY);
    layer->onRemoved();
}

TEST_CASE("Pending feature states preserve loading errors and settle after recovery", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    layer->setFeatureState("42", {});
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::ERROR);

    loader->response = [](const auto &) { return data(emptyStyle); };
    scheduler->stepUntilNextDelayed();
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::NOT_READY);
    layer->update();
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::READY);

    layer->setFeatureState("42", {});
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::NOT_READY);
    layer->update();
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::READY);
    layer->onRemoved();
}

TEST_CASE("Map connectivity recovers vector initialization and reaches other layers", "[vector-loading][network-monitor]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto monitor = std::make_shared<LoadingNetworkMonitor>();
    monitor->update(true);
    map->setNetworkMonitor(monitor);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto vector = remoteLayer(loader);
    auto other = std::make_shared<CountingReloadLayer>();
    map->addLayer(vector);
    map->addLayer(other);
    scheduler->drainUntil(0);
    REQUIRE(other->monitor == monitor);
    REQUIRE(other->reloads == 0);
    REQUIRE(loader->requests.size() == 1);
    REQUIRE(vector->isReadyToRenderOffscreen() == LayerReadyState::ERROR);

    monitor->update(false);
    loader->response = [](const auto &) { return data(emptyStyle); };
    monitor->update(true);
    monitor->update(true);
    REQUIRE(other->reloads == 0);
    scheduler->drainUntil(0); // Does not advance to the style's one-second backoff.
    REQUIRE(other->reloads == 1);
    REQUIRE(loader->requests.size() == 2);
    REQUIRE(vector->getStyleMetadataJson());

    map->removeLayer(other);
    scheduler->drainUntil(0);
    monitor->update(false);
    monitor->update(true);
    scheduler->drainUntil(0);
    REQUIRE(other->reloads == 1);
    REQUIRE(loader->requests.size() == 2);
    map->destroy();
}

TEST_CASE("Replacing or detaching a network monitor invalidates queued reconnects", "[network-monitor]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto layer = std::make_shared<CountingReloadLayer>();
    auto oldMonitor = std::make_shared<LoadingNetworkMonitor>();
    map->setNetworkMonitor(oldMonitor);
    map->addLayer(layer);
    scheduler->drainUntil(0);
    oldMonitor->update(false);
    oldMonitor->update(true);
    auto replacement = std::make_shared<LoadingNetworkMonitor>();
    replacement->update(true);
    map->setNetworkMonitor(replacement);
    scheduler->drainUntil(0);
    REQUIRE(layer->reloads == 0);
    oldMonitor->update(false);
    oldMonitor->update(true);
    replacement->update(false);
    replacement->update(true);
    scheduler->drainUntil(0);
    REQUIRE(layer->reloads == 1);
    replacement->update(false);
    replacement->update(true);
    map->setNetworkMonitor(nullptr);
    scheduler->drainUntil(0);
    REQUIRE(layer->reloads == 1);
    REQUIRE_FALSE(map->getNetworkMonitor());

    map->setNetworkMonitor(replacement);
    replacement->update(false);
    replacement->update(true);
    map->destroy();
    scheduler->drainUntil(0);
    REQUIRE(layer->reloads == 1);
    std::weak_ptr<MapScene> weakMap = map;
    map.reset();
    REQUIRE(weakMap.expired());
}

TEST_CASE("Explicit retry bypasses backoff and invalidates the queued attempt", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    loader->response = [](const auto &) { return data(emptyStyle); };
    layer->forceReload();
    layer->forceReload();
    scheduler->drainUntil(0);
    REQUIRE(loader->requests.size() == 2);
    scheduler->drainUntil(32000);
    REQUIRE(loader->requests.size() == 2);
    REQUIRE(layer->getStyleMetadataJson());
    layer->onRemoved();
}

TEST_CASE("Terminal failures wait for explicit retry without replaying errors to late managers", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [](const auto &) { return data("{"); };
    auto layer = remoteLayer(loader);
    const bool replaceManager = GENERATE(false, true);
    if (replaceManager) layer->setErrorManager(ErrorManager::create());
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(scheduler->retries.empty());
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::ERROR);
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    REQUIRE(errors->notifications == 0);
    layer->setErrorManager(manager);
    REQUIRE(errors->notifications == 0);
    auto states = std::make_shared<LoadingStates>();
    layer->setReadyStateListener(states);
    REQUIRE(states->states == std::vector<LayerReadyState>{LayerReadyState::ERROR});

    layer->forceReload();
    scheduler->drainUntil(0);
    REQUIRE(errors->notifications == 1);
    REQUIRE(errors->errors.size() == 1);
    REQUIRE_FALSE(errors->errors.front().isRecoverable);

    loader->response = [](const auto &) { return data(emptyStyle); };
    layer->forceReload();
    scheduler->drainUntil(0);
    REQUIRE(errors->notifications == 2);
    REQUIRE(errors->errors.empty());
    layer->onRemoved();
}

TEST_CASE("Failed local creation retains its inputs for TileJSON recovery", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto interface = Tiled2dMapVectorLayerInterface::createExplicitly(
        "test", sourceStyle("vector"), true, {loader}, nullptr, nullptr, std::nullopt, nullptr, std::nullopt);
    REQUIRE(interface);
    auto layer = std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(interface);
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    layer->setErrorManager(manager);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(errors->errors.size() == 1);
    REQUIRE(errors->errors.front().url == tileJsonUrl);
    loader->response = [](const auto &) { return data(R"({"tiles":["https://example.test/{z}/{x}/{y}.pbf"]})"); };
    scheduler->stepUntilNextDelayed();
    REQUIRE(errors->errors.empty());
    REQUIRE(layer->isReadyToRenderOffscreen() != LayerReadyState::ERROR);
    layer->onRemoved();
}

TEST_CASE("Provider failure can use the remote URL and provider exceptions remain retryable explicitly", "[vector-loading]") {
    auto provider = std::make_shared<LoadingProvider>(emptyStyle);
    SECTION("Invalid provider JSON") { provider->style = "{"; }
    SECTION("Provider throws") { provider->throws = true; }
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [](const auto &) { return data(emptyStyle); };
    auto layer = std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(Tiled2dMapVectorLayerInterface::createExplicitly(
        "test", styleUrl, false, {loader}, nullptr, provider, std::nullopt, nullptr, std::nullopt));
    REQUIRE(layer);
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(layer->getStyleMetadataJson());
    layer->onRemoved();
}

TEST_CASE("Removal suppresses retries and stale in-flight results", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    SECTION("Queued retry after removal") {
        layer->onAdded(map, 0);
        scheduler->drainUntil(0);
        layer->onRemoved();
        scheduler->drainUntil(32000);
        REQUIRE(loader->requests.size() == 1);
    }
    SECTION("Removal and re-addition during a request") {
        loader->response = [&](const auto &) {
            if (loader->requests.size() == 1) {
                layer->onRemoved();
                layer->onAdded(map, 0);
                return data(emptyStyle);
            }
            REQUIRE_FALSE(layer->getStyleMetadataJson());
            return data(emptyStyle);
        };
        layer->onAdded(map, 0);
        scheduler->drainUntil(0);
        REQUIRE(loader->requests.size() == 2);
        REQUIRE(layer->getStyleMetadataJson());
        layer->onRemoved();
    }
    SECTION("Removed before the initial queued request") {
        layer->onAdded(map, 0);
        layer->onRemoved();
        scheduler->drainUntil(0);
        REQUIRE(loader->requests.empty());
    }
}

TEST_CASE("Errors replace previous details at the same resource URL", "[vector-loading]") {
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    manager->addTiledLayerError({LoaderStatus::ERROR_NETWORK, "offline", "test", styleUrl, true, std::nullopt});
    manager->addTiledLayerError({LoaderStatus::ERROR_OTHER, "invalid JSON", "test", styleUrl, false, std::nullopt});
    REQUIRE(errors->errors.size() == 1);
    REQUIRE(errors->errors.front().errorCode == "invalid JSON");
    REQUIRE_FALSE(errors->errors.front().isRecoverable);
}

TEST_CASE("Error listener registration does not replay stored errors", "[vector-loading]") {
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    REQUIRE(errors->notifications == 0);
    manager->addTiledLayerError({LoaderStatus::ERROR_NETWORK, "offline", "test", styleUrl, true, std::nullopt});
    REQUIRE(errors->notifications == 1);

    auto lateErrors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(lateErrors);
    REQUIRE(lateErrors->notifications == 0);
    REQUIRE(errors->notifications == 1);

    manager->addTiledLayerError({LoaderStatus::ERROR_OTHER, "invalid JSON", "test", styleUrl, false, std::nullopt});
    REQUIRE(lateErrors->notifications == 1);
    REQUIRE(lateErrors->errors.size() == 1);
    REQUIRE(lateErrors->errors.front().errorCode == "invalid JSON");
    manager->removeError(styleUrl);
    REQUIRE(lateErrors->notifications == 2);
    REQUIRE(lateErrors->errors.empty());
}

TEST_CASE("Provider exceptions do not mask a retryable remote failure", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto provider = std::make_shared<LoadingProvider>(emptyStyle);
    provider->throws = true;
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(Tiled2dMapVectorLayerInterface::createExplicitly(
        "test", styleUrl, false, {loader}, nullptr, provider, std::nullopt, nullptr, std::nullopt));
    REQUIRE(layer);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(scheduler->retries == std::vector<int64_t>{1000});
    loader->response = [](const auto &) { return data(emptyStyle); };
    scheduler->stepUntilNextDelayed();
    REQUIRE(layer->getStyleMetadataJson());
    layer->onRemoved();
}

TEST_CASE("Provider-only exceptions reset the loading flag for explicit recovery", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto provider = std::make_shared<LoadingProvider>(emptyStyle);
    provider->throws = true;
    auto layer = std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(Tiled2dMapVectorLayerInterface::createExplicitly(
        "test", std::nullopt, std::nullopt, {}, nullptr, provider, std::nullopt, nullptr, std::nullopt));
    REQUIRE(layer);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::ERROR);
    REQUIRE(scheduler->retries.empty());
    provider->throws = false;
    layer->forceReload();
    scheduler->drainUntil(0);
    REQUIRE(layer->getStyleMetadataJson());
    layer->onRemoved();
}

TEST_CASE("A later source error replaces the old style error and clears on recovery", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    layer->setErrorManager(manager);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(errors->errors.front().url == styleUrl);
    loader->response = [](const std::string &url) {
        return url == styleUrl ? data(sourceStyle("vector"))
                               : DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_TIMEOUT, std::nullopt, nullptr};
    };
    scheduler->stepUntilNextDelayed();
    REQUIRE(errors->errors.size() == 1);
    REQUIRE(errors->errors.front().url == tileJsonUrl);
    loader->response = [](const std::string &url) {
        return data(url == styleUrl ? sourceStyle("vector") : R"({"tiles":["tile.pbf"]})");
    };
    scheduler->stepUntilNextDelayed();
    REQUIRE(errors->errors.empty());
    layer->onRemoved();
}

TEST_CASE("Successful local creation and fallback retain their existing behavior", "[vector-loading]") {
    const auto local = Tiled2dMapVectorLayerInterface::createExplicitly("test",
        R"({"version":8,"sources":{},"layers":[{"id":"bg","type":"background"}]})", true,
        {}, nullptr, nullptr, std::nullopt, nullptr, std::nullopt);
    REQUIRE(local);
    REQUIRE(std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(local)->getLayerDescriptionWithIdentifier("bg"));
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = std::make_shared<Tiled2dMapVectorLayer>("test", styleUrl, emptyStyle,
                                                       std::vector<std::shared_ptr<LoaderInterface>>{loader}, nullptr);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(layer->getStyleMetadataJson());
    REQUIRE(scheduler->retries.empty());
    layer->forceReload();
    scheduler->drainUntil(0);
    REQUIRE(loader->requests.size() == 1);
    layer->onRemoved();
}

TEST_CASE("An in-flight initialization can be removed without waiting for the network", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    std::promise<void> entered;
    std::promise<void> release;
    auto started = entered.get_future();
    auto unblocked = release.get_future();
    loader->response = [&](const auto &) {
        if (loader->requests.size() == 1) {
            entered.set_value();
            unblocked.wait();
            return data(emptyStyle);
        }
        if (layer->getStyleMetadataJson()) throw std::runtime_error("Installed stale style");
        return data(emptyStyle);
    };
    layer->onAdded(map, 0);
    auto worker = std::async(std::launch::async, [&] { scheduler->drainUntil(0); });
    const auto status = started.wait_for(std::chrono::seconds(5));
    if (status == std::future_status::ready) {
        layer->onRemoved();
        layer->onAdded(map, 0);
        layer->forceReload();
    }
    release.set_value();
    worker.get();
    REQUIRE(status == std::future_status::ready);
    REQUIRE(loader->requests.size() == 2);
    REQUIRE(layer->getStyleMetadataJson());
    REQUIRE(layer->isReadyToRenderOffscreen() != LayerReadyState::ERROR);
    layer->onRemoved();
}

TEST_CASE("Readiness and removal release the style mutex before accessing source actors", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [](const auto &) { return data(emptyStyle); };
    auto layer = remoteLayer(loader);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    layer->update();

    auto readyManager = Actor<Tiled2dMapVectorReadyManager>(std::make_shared<Mailbox>(scheduler),
                                                          WeakActor<Tiled2dMapSourceReadyInterface>());
    auto manager = Actor<LoadingLockProbeManager>(std::make_shared<Mailbox>(scheduler),
        WeakActor<Tiled2dMapVectorLayer>(), parse(emptyStyle).mapDescription, nullptr, "probe",
        WeakActor<Tiled2dMapVectorSource>(), readyManager, nullptr);
    LoadingLayerTestAccess::setManager(*layer, manager.strongActor<Tiled2dMapVectorSourceTileDataManager>());
    auto states = std::make_shared<LoadingStates>();
    layer->setReadyStateListener(states);

    int probes = 0;
    bool styleUnlocked = true;
    manager.unsafe()->probe = [&] {
        ++probes;
        // We are inside the actor's mailbox lock. A concurrent tile callback must
        // be able to acquire the style mutex; try_lock makes a regression fail, not hang.
        styleUnlocked &= std::async(std::launch::async, [&] {
            return LoadingLayerTestAccess::canLockStyle(*layer);
        }).get();
    };
    SECTION("Direct offscreen readiness") { layer->isReadyToRenderOffscreen(); }
    SECTION("Listener registration") { layer->setReadyStateListener(states); }
    SECTION("Readiness notification") { LoadingLayerTestAccess::notifyReady(*layer); }
    SECTION("Removal") { layer->onRemoved(); }
    SECTION("Tile updates defer readiness until after releasing their mailbox") {
        manager.syncAccess([&](const auto &) { layer->onRenderPassUpdate("probe", false, {}, {}); });
        REQUIRE(probes == 0);
        layer->update();
    }
    REQUIRE(probes > 0);
    REQUIRE(styleUnlocked);
    manager.unsafe()->probe = {};
    layer->onRemoved();
}

TEST_CASE("Style error listeners can query the map during a concurrent reload", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [](const auto &) { return data("{"); };
    auto layer = remoteLayer(loader);
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    layer->setErrorManager(manager);
    auto reloadGate = std::make_shared<CountingReloadLayer>();
    map->addLayer(reloadGate);
    map->addLayer(layer);
    scheduler->drainUntil(0);
    REQUIRE(errors->errors.size() == 1);

    std::promise<void> enteredReload;
    auto entered = enteredReload.get_future();
    std::promise<void> releaseReload;
    auto release = releaseReload.get_future();
    reloadGate->onReload = [&] {
        enteredReload.set_value();
        release.wait();
    };
    std::future<void> reload;
    bool styleUnlocked = false;
    std::vector<std::shared_ptr<LayerInterface>> observedLayers;
    errors->onChange = [&] {
        if (reload.valid()) return;
        reload = std::async(std::launch::async, [&] { map->forceReload(); });
        if (entered.wait_for(std::chrono::seconds(5)) == std::future_status::ready) {
            // The reload holds layersMutex, but has not reached the vector layer yet.
            styleUnlocked = std::async(std::launch::async, [&] {
                return LoadingLayerTestAccess::canLockStyle(*layer);
            }).get();
        }
        releaseReload.set_value();
        // Skip the blocking query on regression so the test can fail without hanging.
        if (styleUnlocked) observedLayers = map->getLayers();
    };

    SECTION("Reporting a loading failure") { layer->forceReload(); }
    SECTION("Clearing the error on removal") { map->removeLayer(layer); }
    scheduler->drainUntil(0);
    errors->onChange = {};
    REQUIRE(reload.valid());
    reload.get();
    reloadGate->onReload = {};
    REQUIRE(styleUnlocked);
    REQUIRE(observedLayers == map->getLayers());
    map->destroy();
}

TEST_CASE("Removal during a style error notification clears errors in order", "[vector-loading]") {
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto loader = std::make_shared<LoadingTestLoader>();
    auto layer = remoteLayer(loader);
    auto manager = ErrorManager::create();
    auto errors = std::make_shared<LoadingErrors>();
    manager->addErrorListener(errors);
    layer->setErrorManager(manager);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(errors->errors.front().url == styleUrl);

    loader->response = [](const auto &url) {
        return url == styleUrl ? data(sourceStyle("vector"))
                               : DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_TIMEOUT, std::nullopt, nullptr};
    };
    const bool concurrentRemoval = GENERATE(false, true);
    bool removed = false;
    bool removalCompleted = false;
    std::future<void> removal;
    std::vector<std::vector<TiledLayerError>> notifications;
    errors->onChange = [&] {
        notifications.push_back(errors->errors);
        if (!removed && errors->errors.empty()) {
            removed = true;
            if (concurrentRemoval) {
                removal = std::async(std::launch::async, [&] { layer->onRemoved(); });
                removalCompleted = removal.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
            } else {
                layer->onRemoved();
                removalCompleted = true;
            }
        }
    };
    scheduler->stepUntilNextDelayed();
    if (removal.valid()) removal.get();
    errors->onChange = {};
    REQUIRE(removed);
    REQUIRE(removalCompleted);
    REQUIRE(notifications.size() == 3);
    REQUIRE(notifications.front().empty());
    REQUIRE(notifications[1].size() == 1);
    REQUIRE(notifications[1].front().url == tileJsonUrl);
    REQUIRE(notifications.back().empty());
    REQUIRE(errors->errors.empty());
    scheduler->drainUntil(32000);
    REQUIRE(loader->requests.size() == 3);
}

TEST_CASE("Explicit retry finishes initialization after a sprite provider throws", "[vector-loading]") {
    const bool local = GENERATE(false, true);
    const bool withSource = GENERATE(false, true);
    CAPTURE(local, withSource);
    const auto style = withSource
        ? R"({"version":8,"sprite":"sprite","metadata":{"loaded":true},"sources":{"source":{"type":"vector","tiles":["https://example.test/{z}/{x}/{y}.pbf"]}},"layers":[{"id":"line","type":"line","source":"source","source-layer":"lines"}]})"
        : R"({"version":8,"sprite":"sprite","metadata":{"loaded":true},"sources":{},"layers":[]})";
    auto provider = std::make_shared<LoadingProvider>(style);
    if (!local) provider->style = std::nullopt;
    provider->throwsOnSpriteJson = true;
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [style](const auto &url) {
        if (url.find(".pbf") != std::string::npos) return data("");
        return url == styleUrl ? data(style)
                              : DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr};
    };
    auto layer = std::dynamic_pointer_cast<Tiled2dMapVectorLayer>(Tiled2dMapVectorLayerInterface::createExplicitly(
        "test", local ? style : styleUrl, local, {loader}, nullptr, provider, std::nullopt, nullptr, std::nullopt));
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    auto errors = std::make_shared<LoadingErrors>();
    auto errorManager = ErrorManager::create();
    errorManager->addErrorListener(errors);
    layer->setErrorManager(errorManager);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    REQUIRE(layer->isReadyToRenderOffscreen() == LayerReadyState::ERROR);
    REQUIRE_FALSE(LoadingLayerTestAccess::setupComplete(*layer));
    REQUIRE(provider->spriteJsonAttempts == 1);
    REQUIRE(errors->errors.size() == 1);
    REQUIRE(errors->errors.front().errorCode == "Sprite provider failed");
    REQUIRE(scheduler->retries.empty());
    const auto managers = LoadingLayerTestAccess::managers(*layer);
    REQUIRE(managers.size() == (withSource ? 1 : 0));

    provider->throwsOnSpriteJson = false;
    layer->forceReload();
    scheduler->drainUntil(0);
    REQUIRE(provider->spriteJsonAttempts == 2);
    REQUIRE(LoadingLayerTestAccess::setupComplete(*layer));
    REQUIRE(errors->errors.empty());
    REQUIRE(layer->isReadyToRenderOffscreen() != LayerReadyState::ERROR);
    if (!local) REQUIRE(layer->getStyleMetadataJson());
    for (const auto &[source, manager] : managers) {
        REQUIRE(LoadingLayerTestAccess::managers(*layer).at(source).unsafe() == manager.unsafe());
    }
    REQUIRE(std::count(loader->requests.begin(), loader->requests.end(), styleUrl) == (local ? 0 : 1));
    layer->onRemoved();
}

TEST_CASE("Vector layer depth usage follows attachment and style changes without DEM", "[camera][orbit][vector-loading]") {
    struct DepthDescription final : VectorLayerDescription {
        bool depth;
        explicit DepthDescription(bool depth)
            : VectorLayerDescription("geometry", "", "", 0, 22, 0, 22, nullptr, std::nullopt, nullptr, false, false),
              depth(depth) {}
        VectorLayerType getType() override { return VectorLayerType::custom; }
        bool requiresDepth() const override { return depth; }
        std::unique_ptr<VectorLayerDescription> clone() override { return std::make_unique<DepthDescription>(depth); }
    };
    struct Layer final : Tiled2dMapVectorLayer {
        using Tiled2dMapVectorLayer::Tiled2dMapVectorLayer;
        using Tiled2dMapVectorLayer::setMapDescription;
    };
    struct Listener final : MapCameraListenerInterface {
        float horizontalFov = 0;
        void onVisibleBoundsChanged(const RectCoord &, double) override {}
        void onRotationChanged(float) override {}
        void onMapInteraction() override {}
        void onCameraChange(const std::vector<float> &, const std::vector<float> &, const Vec3D &, float, float fov,
                            float, float, float, const Coord &, float) override { horizontalFov = fov; }
    };
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    map->getRenderingContext()->setViewportSize({1179, 2556});
    auto camera = map->getCamera();
    auto listener = std::make_shared<Listener>();
    camera->addListener(listener);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 5000, Coord(4326, 8, 46, 0));
    auto checkLimit = [&](bool limited) {
        camera->update();
        const auto eye = camera->getLastCameraPosition();
        REQUIRE(eye);
        const double distance = std::hypot(eye->x, eye->y, eye->z);
        if (limited) {
            CHECK(distance == Catch::Approx(1.05));
            CHECK(listener->horizontalFov < 1.0);
        } else {
            CHECK(distance * 6378137.0 < 10000);
            CHECK(listener->horizontalFov == Catch::Approx(42.0));
        }
    };
    auto description = parse(emptyStyle).mapDescription;
    description->layers.push_back(std::make_shared<DepthDescription>(true));
    auto layer = std::make_shared<Layer>("depth", description,
        std::make_shared<StringInterner>(ValueKeys::newStringInterner()),
        std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    checkLimit(true);
    layer->onAdded(map, 0);
    checkLimit(false); // No DEM, tile data or GPU objects are required to declare depth usage.
    layer->updateLayerDescription(std::make_shared<DepthDescription>(false));
    checkLimit(true);
    layer->updateLayerDescriptions({std::make_shared<DepthDescription>(true)});
    checkLimit(false);
    layer->setMapDescription(parse(emptyStyle).mapDescription);
    checkLimit(true);
    layer->setMapDescription(description);
    checkLimit(false);
    layer->onRemoved();
    checkLimit(true);
    layer->onAdded(map, 0);
    checkLimit(false);
    layer->onRemoved();
    checkLimit(true);
}

TEST_CASE("Changing between fill and extrusion requests tile replacement", "[vector-loading][fill-extrusion]") {
    class ReplacementProbe final : public Tiled2dMapVectorSourceVectorTileDataManager {
    public:
        using Tiled2dMapVectorSourceVectorTileDataManager::Tiled2dMapVectorSourceVectorTileDataManager;
        std::vector<bool> replacements;
        void updateLayerDescription(std::shared_ptr<VectorLayerDescription>, int32_t, bool replace) override {
            replacements.push_back(replace);
        }
    };
    const std::string style = R"({"version":8,"sources":{"probe":{"type":"vector","tiles":["https://example.test/{z}/{x}/{y}.pbf"]}},"layers":[{"id":"building","type":"fill","source":"probe"}]})";
    auto scheduler = std::make_shared<LoadingTestScheduler>();
    auto map = loadingMap(scheduler);
    map->getRenderingContext()->setViewportSize({1179, 2556});
    auto camera = map->getCamera();
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 5000, Coord(4326, 8, 46, 0));
    auto checkLimit = [&](bool limited) {
        camera->update();
        const auto eye = camera->getLastCameraPosition();
        REQUIRE(eye);
        const double distance = std::hypot(eye->x, eye->y, eye->z);
        if (limited) CHECK(distance == Catch::Approx(1.05));
        else CHECK(distance * 6378137.0 < 10000);
    };
    auto loader = std::make_shared<LoadingTestLoader>();
    loader->response = [&](const auto &) { return data(style); };
    auto layer = remoteLayer(loader);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    auto ready = Actor<Tiled2dMapVectorReadyManager>(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapSourceReadyInterface>());
    auto manager = Actor<ReplacementProbe>(std::make_shared<Mailbox>(scheduler), WeakActor<Tiled2dMapVectorLayer>(),
        parse(style).mapDescription, nullptr, "probe", WeakActor<Tiled2dMapVectorSource>(), ready, nullptr);
    LoadingLayerTestAccess::setManager(*layer, manager.strongActor<Tiled2dMapVectorSourceTileDataManager>());
    auto fill = parse(style).mapDescription->layers.front();
    auto extrusion = parse(R"({"version":8,"sources":{"probe":{"type":"vector","tiles":["https://example.test/{z}/{x}/{y}.pbf"]}},"layers":[{"id":"building","type":"fill-extrusion","source":"probe"}]})")
        .mapDescription->layers.front();
    checkLimit(true);
    SECTION("Single update") {
        layer->updateLayerDescription(extrusion);
        checkLimit(false);
        layer->updateLayerDescription(extrusion);
        checkLimit(false);
        layer->updateLayerDescription(fill);
        checkLimit(true);
    }
    SECTION("Batch update") {
        layer->updateLayerDescriptions({extrusion});
        checkLimit(false);
        layer->updateLayerDescriptions({extrusion});
        checkLimit(false);
        layer->updateLayerDescriptions({fill});
        checkLimit(true);
    }
    scheduler->drainUntil(0);
    CHECK(manager.unsafe()->replacements == std::vector<bool>{true, false, true});
    layer->onRemoved();
}

TEST_CASE("Render source updates wait for an active render-pass snapshot", "[vector-loading][terrain-concurrency]") {
    const auto description = parse(emptyStyle).mapDescription;
    REQUIRE(description);
    auto layer = std::make_shared<Tiled2dMapVectorLayer>("concurrent", description,
        std::make_shared<StringInterner>(ValueKeys::newStringInterner()),
        std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    auto snapshotLock = LoadingLayerTestAccess::lockRenderPasses(*layer);
    std::promise<void> started;
    auto writer = std::async(std::launch::async, [&] {
        started.set_value();
        layer->onRenderPassUpdate("terrain-refresh", false, {});
    });
    started.get_future().wait();
    CHECK(writer.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
    // The writer must not mutate the source map before it can replace the snapshot.
    CHECK_FALSE(LoadingLayerTestAccess::hasRenderSource(*layer, "terrain-refresh"));
    snapshotLock.unlock();
    REQUIRE(writer.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    writer.get();
    CHECK(LoadingLayerTestAccess::hasRenderSource(*layer, "terrain-refresh"));
}
