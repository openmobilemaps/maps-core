#include "map/layers/tiled/vector/sourcemanagers/ExtrusionTileCoverage.h"
#include "LineVertex.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/CancellableTestLoader.h"
#include "CoordinateConversionHelper.h"
#include "CoordinateSystemFactory.h"
#include "DataLoaderResult.h"
#include "DataLoaderResultFutureInterface.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "Epsg4326Tiled2dMapLayerConfig.h"
#include "LoaderInterface.h"
#include "MapCamera3d.h"
#include "MapCamera3dMode.h"
#include "MapCameraListenerInterface.h"
#include "MapScene.h"
#include "MapCallbackInterface.h"
#include "MapReadyCallbackInterface.h"
#include "RenderPass.h"
#include "RenderObject.h"
#include "RenderTargetInterface.h"
#include "RendererInterface.h"
#include "Matrix.h"
#include "MatrixD.h"
#include "RenderingContextInterface.h"
#include "SceneInterface.h"
#include "TextureHolderInterface.h"
#include "TextureLoaderResult.h"
#include "Tiled2dMap3dDistanceBasedTerrainSelector.h"
#include "Tiled2dMap3dTileSelectionHelpers.h"
#include "Tiled2dMapElevationProvider.h"
#include "Tiled2dMapRasterDemSource.h"
#include "TerrainGeometryLayer.h"
#include "Tiled2dMapRasterSource.h"
#include "Tiled2dMapSource.h"
#include "TileCacheMemory.h"
#include "TileCacheMemoryState.h"
#include "Tiled2dMapLayer.h"
#include "Tiled2dMapVectorTile.h"
#include "LineLayer.h"
#include "LineFactory.h"
#include "TessellationSettings.h"
#include "OwnedBytesHelper.h"
#include "helper/TestScheduler.h"
#include "helper/StubGraphicsFactory.h"
#include <set>

#include "Tiled2dMapSourceImpl.h"

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_get_random_seed.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_all.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <limits>
#include <list>
#include <memory>
#include <random>
#include <string>
#include <vector>

class TestTiled2dMapVectorSource : public Tiled2dMapSource<std::shared_ptr<DataLoaderResult>, std::string> {
  public:
    TestTiled2dMapVectorSource(std::shared_ptr<Tiled2dMapLayerConfig> layerConfig, std::shared_ptr<TestScheduler> scheduler,
                               std::vector<std::shared_ptr<LoaderInterface>> loaders, float screenDensityPpi = 62.0f)
        : Tiled2dMapSource(MapConfig(CoordinateSystemFactory::getEpsg3857System()), layerConfig,
                           CoordinateConversionHelperInterface::independentInstance(), scheduler, screenDensityPpi, loaders.size(), "layer")
        , layerConfig(layerConfig)
        , loaders(loaders) {}

    // Constructor for the 3D camera path (onCameraChange), which needs a real render-system aware
    // conversion helper and a globe map coordinate system.
    TestTiled2dMapVectorSource(MapConfig mapConfig, std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper,
                               std::shared_ptr<Tiled2dMapLayerConfig> layerConfig, std::shared_ptr<TestScheduler> scheduler,
                               std::vector<std::shared_ptr<LoaderInterface>> loaders)
        : Tiled2dMapSource(mapConfig, layerConfig, conversionHelper, scheduler, 62, loaders.size(), "layer")
        , layerConfig(layerConfig)
        , loaders(loaders) {}

    // Last tile pyramid emitted by the selector, captured for assertions.
    std::vector<VisibleTilesLayer> capturedLayers;
    bool expensivePostLoading = false;
    size_t postLoadingCalls = 0;
    size_t tileUpdates = 0;

    size_t capturedTileCount() const {
        size_t n = 0;
        for (const auto &layer : capturedLayers) {
            n += layer.visibleTiles.size();
        }
        return n;
    }

    std::unordered_set<Tiled2dMapTileInfo> getCurrentTiles() const {
        std::unordered_set<Tiled2dMapTileInfo> tiles;
        for (const auto &tile : currentTiles) {
            tiles.insert(tile.first);
        }
        return tiles;
    }

    std::unordered_map<Tiled2dMapTileInfo, TileState> getCurrentTileStates() const {
        std::unordered_map<Tiled2dMapTileInfo, TileState> states;
        for (const auto &tile : currentTiles) {
            states.emplace(tile.first, tile.second.state);
        }
        return states;
    }

    std::unordered_map<std::string, std::string> getCurrentTileUrlsAndData() const {
        std::unordered_map<std::string, std::string> tiles;
        for (const auto &tile : currentTiles) {
            tiles.emplace(layerConfig->getTileUrl(tile.first.x, tile.first.y, tile.first.t, tile.first.zoomIdentifier),
                          tile.second.result);
        }
        return tiles;
    }

    size_t numLoadingOrQueued() const {
        size_t n = currentlyLoading.size();
        for (const auto &queue : loadingQueues) {
            n += queue.size();
        }
        return n;
    }

    int64_t waitTimeAfterRetry(int retry) const { return std::min((1 << retry) * MIN_WAIT_TIME, MAX_WAIT_TIME); }

    size_t cameraSelectionHashForTest() const { return lastCameraInputHash; }

    void onVisibleTilesChangedForTest(const std::vector<VisibleTilesLayer> &pyramid, bool enforceMultipleLevels,
                                      int keepZoomLevelOffset = 0) {
        onVisibleTilesChanged(pyramid, enforceMultipleLevels, keepZoomLevelOffset);
    }

    void enableDisplacedTerrainTileSelectionForTest() { setDisplacedTerrainTileSelectionEnabled(true); }

    void seedTileForTest(const Tiled2dMapTileInfo &tile, bool ready) {
        const auto &bounds = tile.bounds;
        PolygonCoord tileBounds({bounds.topLeft,
                                 Coord(bounds.topLeft.systemIdentifier, bounds.bottomRight.x, bounds.topLeft.y, 0),
                                 bounds.bottomRight,
                                 Coord(bounds.topLeft.systemIdentifier, bounds.topLeft.x, bounds.bottomRight.y, 0)}, {});
        currentTiles.emplace(tile, TileWrapper<std::string>("data", {}, tileBounds, GPCPolygonHolder(), 0, 0.0));
        if (ready) {
            readyTiles.insert(tile);
        }
    }

    void prepareExtrusionReplacementForTest(int zoom) {
        currentZoomLevelIdentifier = zoom;
        maskTileGeometryTileSelectionOptimizationEnabled = true;
        for (auto &[tile, wrapper] : currentTiles) {
            currentVisibleTiles.insert(tile);
            gpc_set_polygon({wrapper.tileBounds}, wrapper.tilePolygon.set());
        }
    }

    void updateTileMasksForTest() { updateTileMasks(); }

    void setMaskViewForTest(int zoom, const std::vector<PolygonCoord> &viewBounds) {
        currentZoomLevelIdentifier = zoom;
        currentViewBounds = viewBounds;
    }

    const std::vector<PolygonCoord> &tileMasksForTest(const Tiled2dMapTileInfo &tile) const { return currentTiles.at(tile).masks; }

    size_t tileMaskCountForTest(const Tiled2dMapTileInfo &tile) const { return currentTiles.at(tile).masks.size(); }

    std::unordered_map<size_t, std::map<Tiled2dMapTileInfo, ErrorInfo>> getErrorTiles() const { return errorTiles; }

    void startLoadingForTest(const Tiled2dMapTileInfo &tile) {
        currentVisibleTiles.insert(tile);
        performLoadingTask(tile, 0);
    }

    void cancelLoadingForTest(const Tiled2dMapTileInfo &tile) {
        auto loading = currentlyLoading.find(tile);
        REQUIRE(loading != currentlyLoading.end());
        cancelLoad(tile, loading->second.loaderIndex);
        currentlyLoading.erase(loading);
    }

    void notifyTilesUpdates() override { ++tileUpdates; }

  protected:
    void cancelLoad(Tiled2dMapTileInfo tile, size_t loaderIndex) override {
        loaders[loaderIndex]->cancel(layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier));
    }

    ::djinni::Future<std::shared_ptr<DataLoaderResult>> loadDataAsync(Tiled2dMapTileInfo tile, size_t loaderIndex) override {
        auto url = layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier);
        return loaders[loaderIndex]
            ->loadDataAsync(std::move(url), std::nullopt)
            .then([](djinni::Future<DataLoaderResult> r) -> std::shared_ptr<DataLoaderResult> {
                return std::make_shared<DataLoaderResult>(r.get());
            });
    }
    
    djinni::Future<std::shared_ptr<DataLoaderResult>> getDataRefreshFuture(std::shared_ptr<DataLoaderResult> loadedData) override {
        auto promise = std::make_shared<djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
        loadedData->refresh->get().then([promise](djinni::Future<DataLoaderResult> result) {
            promise->setValue(std::make_shared<DataLoaderResult>(result.get()));
        });
        return promise->getFuture();
    }

    bool hasExpensivePostLoadingTask() override { return expensivePostLoading; }

    std::string postLoadingTask(std::shared_ptr<DataLoaderResult> loadedData, Tiled2dMapTileInfo tile, uint64_t requestId, std::stop_token stopToken) override {
        ++postLoadingCalls;
        if (!loadedData->data.has_value()) {
            return std::string{};
        }
        return std::string((const char *)loadedData->data->buf(), loadedData->data->len());
    }

  private:
    std::vector<std::shared_ptr<LoaderInterface>> loaders;
    std::shared_ptr<Tiled2dMapLayerConfig> layerConfig;
};

class TestTiled2dMapRasterSource : public Tiled2dMapRasterSource {
  public:
    explicit TestTiled2dMapRasterSource(std::shared_ptr<Tiled2dMapLayerConfig> layerConfig,
                                        std::shared_ptr<TestScheduler> scheduler = std::make_shared<TestScheduler>(),
                                        std::vector<std::shared_ptr<LoaderInterface>> loaders = {},
                                        float screenDensityPpi = 62.0f)
        : Tiled2dMapRasterSource(MapConfig(CoordinateSystemFactory::getEpsg3857System()), layerConfig,
                                 CoordinateConversionHelperInterface::independentInstance(),
                                 scheduler, loaders, {}, screenDensityPpi, "layer") {}

    void seedCrossfadeTiles(const Tiled2dMapTileInfo &previousTile, const Tiled2dMapTileInfo &currentTile,
                            double currentPrecisionMetric) {
        currentTiles.clear();
        readyTiles.clear();
        zoomLevelFadeInfos.clear();
        currentZoomLevelIdentifier = currentTile.zoomIdentifier;

        addCurrentTile(previousTile, 0.5);
        addCurrentTile(currentTile, currentPrecisionMetric);
        readyTiles.insert(previousTile);
        readyTiles.insert(currentTile);
    }

    void updateZoomLevelFadesForTest() { updateZoomLevelFades(); }

    void addPendingCrossfadeTile(const Tiled2dMapTileInfo &tile, double precisionMetric) {
        addCurrentTile(tile, precisionMetric);
        currentTiles.at(tile).state = TileState::IN_SETUP;
    }

    const std::unordered_map<Tiled2dMapTileInfo, Tiled2dMapTileFadeInfo> &fadeInfos() const {
        return zoomLevelFadeInfos;
    }

    void notifyTilesUpdates() override {}

  private:
    void addCurrentTile(const Tiled2dMapTileInfo &tile, double precisionMetric) {
        const std::shared_ptr<TextureHolderInterface> texture;
        auto entry = currentTiles.emplace(
            tile,
            TileWrapper<std::shared_ptr<TextureHolderInterface>>(
                texture, {}, PolygonCoord({}, {}), GPCPolygonHolder(), 0, precisionMetric));
        entry.first->second.state = TileState::VISIBLE;
    }
};

class NothingTextureTestLoader : public LoaderInterface {
  public:
    virtual TextureLoaderResult loadTexture(const std::string &url, const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        return loadTextureAsync(url, etag, generateMipmaps, premultiplyAlpha).get();
    }

    virtual ::djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &url,
                                                                   const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        auto promise = ::djinni::Promise<TextureLoaderResult>();
        promise.setValue(TextureLoaderResult{nullptr, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
        return promise.getFuture();
    }

    virtual DataLoaderResult loadData(const std::string &url, const std::optional<std::string> &etag) override {
        assert(false);
        std::abort();
    }

    virtual ::djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url,
                                                             const std::optional<std::string> &etag) override {
        assert(false);
        std::abort();
    }

    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }

    virtual void cancel(const std::string &url) override {}
};

// For tests where we dont look at the loaded data, returns no data, successfully, immediately.
class NothingTestLoader : public LoaderInterface {
  public:
    virtual TextureLoaderResult loadTexture(const std::string &url, const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        assert(false);
        std::abort();
    }

    virtual ::djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &url,
                                                                   const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        assert(false);
        std::abort();
    }

    virtual DataLoaderResult loadData(const std::string &url, const std::optional<std::string> &etag) override {
        return loadDataAsync(url, etag).get();
    }

    virtual ::djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url,
                                                             const std::optional<std::string> &etag) override {
        auto promise = ::djinni::Promise<DataLoaderResult>();
        promise.setValue(DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
        return promise.getFuture();
    }

    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }

    virtual void cancel(const std::string &url) override {
        assert(false);
        std::abort();
    }
};

class BlockingTestLoader : public LoaderInterface {
  public:
    // data: URL -> data string
    BlockingTestLoader(std::unordered_map<std::string, std::string> data, float errorRate = 0.f)
        : data(std::move(data))
        , errorRnd(Catch::getSeed())
        , errorRate(errorRate) {}

    virtual TextureLoaderResult loadTexture(const std::string &url, const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        assert(false);
        std::abort();
    }

    virtual ::djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &url,
                                                                   const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        assert(false);
        std::abort();
    }

    virtual DataLoaderResult loadData(const std::string &url, const std::optional<std::string> &etag) override {
        return loadDataAsync(url, etag).get();
    }

    virtual ::djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url,
                                                             const std::optional<std::string> &etag) override {
        std::unique_lock lock(mutex);
        ++requestCount;
        auto &load = blockedLoads.emplace_back(BlockedLoad{url, djinni::Promise<DataLoaderResult>()});
        return load.promise.getFuture();
    }

    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }

    // Model loaders that cannot stop a request already in flight.
    virtual void cancel(const std::string &url) override { cancelledUrls.push_back(url); }

    std::vector<std::string> cancelledUrls;
    size_t requestCount = 0;

  public:
    bool unblockFirst() {
        std::unique_lock lock(mutex);
        if (blockedLoads.empty()) {
            return false;
        }
        auto load = std::move(blockedLoads.front());
        blockedLoads.pop_front();
        lock.unlock();

        unblock(std::move(load));
        return true;
    }

    bool unblockAll() {
        if (!unblockFirst()) {
            return false;
        }
        while (unblockFirst()) {
            // keep at it
        }
        return true;
    }

    void setErrorRate(float errorRate_) { errorRate = errorRate_; }

  private:
    struct BlockedLoad {
        std::string url;
        djinni::Promise<DataLoaderResult> promise;
    };

  private:
    void unblock(BlockedLoad load) {
        auto it = data.find(load.url);
        if (it != data.end()) {
            if (errorRate == 0.f || std::uniform_real_distribution<float>(0.f, 1.f)(errorRnd) > errorRate) {
                load.promise.setValue(DataLoaderResult{djinni::DataRef(it->second), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
            } else {
                load.promise.setValue(
                    DataLoaderResult{djinni::DataRef(it->second), std::nullopt, LoaderStatus::ERROR_OTHER, "random error", nullptr});
            }
        } else {
            load.promise.setValue(DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr});
        }
    }

  private:
    const std::unordered_map<std::string, std::string> data;
    float errorRate;
    std::default_random_engine errorRnd;

    std::mutex mutex;
    std::list<BlockedLoad> blockedLoads;
};



static std::shared_ptr<Epsg3857Tiled2dMapLayerConfig> createTestLayerConfig(int maxZoomLevel = 20) {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen =
        false; // Important, otherwise the onVisibleBoundsChanged does not pick up the (in the tests) expected zoom level.
    return std::make_shared<Epsg3857Tiled2dMapLayerConfig>("mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
                                                           Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, maxZoomLevel));
}

TEST_CASE("Subdivision factors share bounds for raster and displaced terrain", "[terrain-factor]") {
    class Raster final : public Tiled2dMapRasterLayer {
    public:
        using Tiled2dMapRasterLayer::Tiled2dMapRasterLayer;
        using Tiled2dMapRasterLayer::tileSubdivisionFactor;
    };
    class Terrain final : public TerrainGeometryLayer {
    public:
        using TerrainGeometryLayer::TerrainGeometryLayer;
        using TerrainGeometryLayer::tileSubdivisionFactor;
    };
    const auto config = createTestLayerConfig();
    Raster raster(config, {});
    Terrain terrain(config);
    CHECK(raster.tileSubdivisionFactor(0) == 5);
    CHECK(terrain.tileSubdivisionFactor(0) == 5);
    raster.set3dSubdivisionFactor(9);
    CHECK(raster.tileSubdivisionFactor(0) == 5);
    terrain.set3dSubdivisionFactor(9);
    CHECK(terrain.tileSubdivisionFactor(0) == 5);
    CHECK(terrain.tileSubdivisionFactor(4) == 5);
    terrain.set3dSubdivisionFactor(7);
    CHECK(terrain.tileSubdivisionFactor(4) == 5);
    terrain.set3dSubdivisionFactor(4);
    CHECK(terrain.tileSubdivisionFactor(0) == 4);
    CHECK(terrain.tileSubdivisionFactor(2) == 5);
    terrain.set3dSubdivisionFactor(std::numeric_limits<int32_t>::max());
    CHECK(terrain.tileSubdivisionFactor(4) == 5);
    raster.set3dSubdivisionFactor(std::numeric_limits<int32_t>::max());
    CHECK(raster.tileSubdivisionFactor(4) == 5);
}

TEST_CASE("Tile dispatch skips known unavailable tiles without blocking later available loads") {
    class CountingLoader : public NothingTestLoader {
    public:
        int requests = 0;
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url, const std::optional<std::string> &etag) override {
            ++requests;
            return NothingTestLoader::loadDataAsync(url, etag);
        }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<CountingLoader>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    source->setTileAvailabilityProvider([](const auto &) -> std::optional<bool> { return false; });
    source->startLoadingForTest(tile);
    CHECK(loader->requests == 0);
    CHECK(source->numLoadingOrQueued() == 0);
    source->setTileAvailabilityProvider([](const auto &) -> std::optional<bool> { return true; });
    source->startLoadingForTest(tile);
    CHECK(loader->requests == 1);
    scheduler->drain();
}

TEST_CASE("Cancelled tile requests do not become loading errors") {
    auto layerConfig = createTestLayerConfig();
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<CancellableTestLoader>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    auto bounds = CoordinateSystemFactory::getEpsg3857System().bounds;
    Tiled2dMapTileInfo tile{bounds, 0, 0, 0, 0, 0};
    source->startLoadingForTest(tile);
    source->cancelLoadingForTest(tile);
    scheduler->drain();

    REQUIRE(source->getErrorTiles().empty());
    CHECK(source->tileUpdates == 0);
    REQUIRE(source->isReadyToRenderOffscreen() == LayerReadyState::NOT_READY);
}

TEST_CASE("Terminal tile failures and empty refreshes publish readiness changes", "[map-readiness][tile-loading]") {
    class Source final : public TestTiled2dMapVectorSource {
      public:
        using TestTiled2dMapVectorSource::TestTiled2dMapVectorSource;
        void retainNonVisibleRequest() {
            receivedVisibleBounds = true;
            currentVisibleTiles.clear();
        }
    };
    class Loader final : public NothingTestLoader {
      public:
        djinni::Promise<DataLoaderResult> completion;
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &, const std::optional<std::string> &) override {
            return completion.getFuture();
        }
    };
    class Refresh final : public DataLoaderResultFutureInterface {
      public:
        djinni::Promise<DataLoaderResult> completion;
        djinni::Future<DataLoaderResult> get() override { return completion.getFuture(); }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<Loader>();
    auto source = std::make_shared<Source>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    source->startLoadingForTest(tile);

    SECTION("A visible failure publishes without another camera update") {
        const auto status = GENERATE(LoaderStatus::ERROR_404, LoaderStatus::ERROR_NETWORK);
        loader->completion.setValue(DataLoaderResult{std::nullopt, std::nullopt, status, "failure", nullptr});
        scheduler->drainUntil(0);
        CHECK(source->numLoadingOrQueued() == 0);
        CHECK(source->tileUpdates == 1);
    }
    SECTION("Completing a retained non-visible request publishes readiness") {
        // Older pyramid levels can remain loading-relevant outside the current visible level.
        source->retainNonVisibleRequest();
        REQUIRE(source->isReadyToRenderOffscreen() == LayerReadyState::NOT_READY);
        const auto status = GENERATE(LoaderStatus::OK, LoaderStatus::ERROR_404, LoaderStatus::ERROR_NETWORK);
        loader->completion.setValue(DataLoaderResult{djinni::DataRef(std::string("data")), std::nullopt, status,
                                                     std::nullopt, nullptr});
        scheduler->drainUntil(0);
        CHECK(source->numLoadingOrQueued() == 0);
        CHECK(source->isReadyToRenderOffscreen() == LayerReadyState::READY);
        CHECK(source->tileUpdates == 1);
    }
    SECTION("A cached tile's terminal refresh publishes without replacing its data") {
        auto refresh = std::make_shared<Refresh>();
        loader->completion.setValue(DataLoaderResult{djinni::DataRef(std::string("cached")), std::nullopt, LoaderStatus::OK,
                                                     std::nullopt, refresh});
        scheduler->drain();
        REQUIRE(source->numLoadingOrQueued() == 1);
        REQUIRE(source->tileUpdates == 1);
        const auto status = GENERATE(LoaderStatus::OK, LoaderStatus::ERROR_NETWORK);
        refresh->completion.setValue(DataLoaderResult{std::nullopt, std::nullopt, status, std::nullopt, nullptr});
        scheduler->drain();
        CHECK(source->numLoadingOrQueued() == 0);
        CHECK(source->tileUpdates == 2);
        REQUIRE(source->getCurrentTileUrlsAndData().size() == 1);
        CHECK(source->getCurrentTileUrlsAndData().begin()->second == "cached");
    }
}

TEST_CASE("Failed raster requests wake a sleeping map readiness observer", "[map-readiness][tile-loading]") {
    class Loader final : public NothingTextureTestLoader {
      public:
        std::vector<std::shared_ptr<djinni::Promise<TextureLoaderResult>>> pending;
        djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
            auto request = std::make_shared<djinni::Promise<TextureLoaderResult>>();
            pending.push_back(request);
            return request->getFuture();
        }
    };
    class Frames final : public MapCallbackInterface {
      public:
        int requests = 0;
        void invalidate() override { ++requests; }
        void onMapResumed() override {}
    };
    class Ready final : public MapReadyCallbackInterface {
      public:
        std::vector<LayerReadyState> states;
        void stateDidUpdate(LayerReadyState state) override { states.push_back(state); }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<Loader>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 62, false);
    auto frames = std::make_shared<Frames>();
    auto ready = std::make_shared<Ready>();
    map->setCallbackHandler(frames);
    map->addLayer(std::make_shared<Tiled2dMapRasterLayer>(
        createTestLayerConfig(0), std::vector<std::shared_ptr<LoaderInterface>>{loader}, false));
    scheduler->drain();
    map->resume();
    scheduler->drain();
    map->setReadyStateListener(ready);
    map->prepare();
    REQUIRE(!loader->pending.empty());
    REQUIRE(ready->states.back() == LayerReadyState::NOT_READY);

    map->resetIsInvalidated();
    const auto requestsBeforeCompletion = frames->requests;
    for (const auto &request : loader->pending) {
        request->setValue(TextureLoaderResult{nullptr, std::nullopt, LoaderStatus::ERROR_404, "missing", nullptr});
    }
    scheduler->drain();
    CHECK(frames->requests > requestsBeforeCompletion);
    map->prepare();
    CHECK(ready->states.back() == LayerReadyState::ERROR);
    map->destroy();
}

TEST_CASE("Removing a tiled layer cancels loads and prevents queued and late work", "[tile-removal]") {
    class Layer final : public Tiled2dMapLayer {
      public:
        void update() override {}
        std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override { return {}; }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto config = createTestLayerConfig(4);
    const auto bounds = CoordinateSystemFactory::getEpsg3857System().bounds;
    auto loader = std::make_shared<BlockingTestLoader>(std::unordered_map<std::string, std::string>{});
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        config, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    auto layer = std::make_shared<Layer>();
    layer->setSourceInterfaces({WeakActor<Tiled2dMapSourceInterface>(source->mailbox, source)});
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 62, false);
    map->addLayer(layer);
    scheduler->drain();
    const auto zoom = config->getZoomLevelInfos().at(4).zoom;
    source->onVisibleBoundsChanged(bounds, 0, zoom);
    REQUIRE(loader->requestCount > 0);
    REQUIRE(source->numLoadingOrQueued() > loader->requestCount);
    const auto started = loader->requestCount;

    SECTION("Removal while resumed") { map->resume(); }
    SECTION("Removal while already paused") { map->pause(); }
    map->removeLayer(layer);
    scheduler->drain();
    CHECK(loader->cancelledUrls.size() == started);
    CHECK(source->numLoadingOrQueued() == 0);

    // Late completions and even queued resume/camera/retry operations must not restart a detached source.
    loader->unblockAll();
    source->resume();
    source->onVisibleBoundsChanged(bounds, 0, zoom);
    source->forceReload();
    scheduler->drain();
    CHECK(loader->requestCount == started);
    CHECK(source->getErrorTiles().empty());
    CHECK(source->getCurrentTiles().empty());

    map->addLayer(layer);
    map->resume();
    scheduler->drain();
    source->onVisibleBoundsChanged(bounds, 0, zoom);
    CHECK(loader->requestCount > started);
    map->destroy();
    loader->unblockAll();
    scheduler->drain();
}

TEST_CASE("Detaching invalidates tile requests before synchronous cancellation", "[tile-removal]") {
    class Loader final : public CancellableTestLoader {
      public:
        int cancellations = 0;
        void cancel(const std::string &url) override {
            ++cancellations;
            CancellableTestLoader::cancel(url);
        }
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<Loader>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    source->startLoadingForTest(tile);
    source->setLayerAttached(false);
    scheduler->drain();
    CHECK(loader->cancellations == 1);
    CHECK(source->numLoadingOrQueued() == 0);
    CHECK(source->getErrorTiles().empty());
    source->setLayerAttached(false); // Idempotent even when the loader resolves cancellation inline.
}

TEST_CASE("Superseded tile requests do not invoke post-loading hooks") {
    auto layerConfig = createTestLayerConfig();
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<BlockingTestLoader>(
        std::unordered_map<std::string, std::string>{{"test-data://tile/0/0/0", "current"}});
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->expensivePostLoading = GENERATE(false, true);
    const bool supersedeAfterDownload = GENERATE(false, true);
    const auto bounds = CoordinateSystemFactory::getEpsg3857System().bounds;
    const Tiled2dMapTileInfo tile{bounds, 0, 0, 0, 0, 0};
    source->startLoadingForTest(tile);
    if (supersedeAfterDownload) {
        REQUIRE(loader->unblockFirst());
    }
    const auto callsBeforeSuperseding = source->postLoadingCalls;
    source->cancelLoadingForTest(tile);
    source->startLoadingForTest(tile);
    if (!supersedeAfterDownload) {
        REQUIRE(loader->unblockFirst());
    }
    scheduler->drain();
    REQUIRE(source->postLoadingCalls == callsBeforeSuperseding);
    CAPTURE(source->expensivePostLoading);
    CAPTURE(supersedeAfterDownload);
    REQUIRE(source->numLoadingOrQueued() == 1);
    REQUIRE(source->getCurrentTiles().empty());
    REQUIRE(loader->unblockFirst());
    scheduler->drain();
    REQUIRE(source->postLoadingCalls == callsBeforeSuperseding + 1);
    REQUIRE(source->getCurrentTiles().size() == 1);
    REQUIRE(source->numLoadingOrQueued() == 0);
}

class PostLoadingTestTexture final : public TextureHolderInterface {
  public:
    explicit PostLoadingTestTexture(uint8_t height) : height(height) {}
    std::function<void()> duringDecode;
    bool returnEmpty = false;
    int32_t getImageWidth() override { return 1; }
    int32_t getImageHeight() override { return 1; }
    int32_t getTextureWidth() override { return 1; }
    int32_t getTextureHeight() override { return 1; }
    int32_t attachToGraphics() override { return 0; }
    void clearFromGraphics() override {}
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getTextureRgbaBytes() override {
        if (duringDecode) {
            auto callback = std::move(duringDecode);
            callback();
        }
        if (returnEmpty) return djinni::DataRef(std::vector<uint8_t>{});
        const std::vector<uint8_t> bytes{height, 0, 0, 255};
        return djinni::DataRef(bytes);
    }
  private:
    uint8_t height;
};

class DeferredTerrainLoader final : public CancellableTestLoader {
  public:
    std::vector<std::shared_ptr<djinni::Promise<TextureLoaderResult>>> requests;
    djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &,
                                                        const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        auto promise = std::make_shared<djinni::Promise<TextureLoaderResult>>();
        requests.push_back(promise);
        return promise->getFuture();
    }
    // Model a response already in flight when cancellation happens.
    void cancel(const std::string &) override {}
    void finish(size_t index, const std::shared_ptr<TextureHolderInterface> &texture) {
        requests.at(index)->setValue(TextureLoaderResult(texture, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
    }
};

class PostLoadingTestDemSource final : public Tiled2dMapRasterDemSource {
  public:
    PostLoadingTestDemSource(const std::shared_ptr<Tiled2dMapLayerConfig> &config,
                            const std::shared_ptr<TestScheduler> &scheduler,
                            const std::vector<std::shared_ptr<LoaderInterface>> &loaders = {},
                            std::shared_ptr<GraphicsObjectFactoryInterface> decoder = nullptr)
        : Tiled2dMapRasterDemSource(MapConfig(CoordinateSystemFactory::getEpsg3857System()), config,
              CoordinateConversionHelperInterface::independentInstance(), scheduler, loaders, {}, 62, "dem", Vec3D(255, 0, 0), 0, std::move(decoder)) {}
    using Tiled2dMapRasterDemSource::loadDataAsync;
    void cancelRequest(const Tiled2dMapTileInfo &tile) {
        cancelLoad(tile, 0);
        currentlyLoading.erase(tile);
    }
    auto grid(const Tiled2dMapTileInfo &tile) {
        const auto tiles = getCurrentTiles();
        for (const auto &entry : tiles) {
            if (entry.tileInfo.tileInfo == tile) return entry.cpuElevationGrid;
        }
        return std::shared_ptr<CpuElevationGrid>{};
    }

    void setRequest(const Tiled2dMapTileInfo &tile, uint64_t id) {
        currentlyLoading.insert_or_assign(tile, LoadingInfo{0, id});
    }
    void decode(const Tiled2dMapTileInfo &tile, uint64_t id, const std::shared_ptr<TextureHolderInterface> &texture) {
        auto loaded = std::make_shared<TextureLoaderResult>(texture, std::nullopt, LoaderStatus::OK, std::nullopt, nullptr);
        postLoadingTask(loaded, tile, id, std::stop_token{});
    }
    void seedCurrent(const Tiled2dMapTileInfo &tile, const std::shared_ptr<TextureHolderInterface> &texture) {
        currentTiles.emplace(tile, TileWrapper<std::shared_ptr<TextureHolderInterface>>(
            texture, {}, PolygonCoord({}, {}), GPCPolygonHolder(), 0, 0.0));
    }
};

TEST_CASE("Shared DEM loads without a registered request do not publish elevation", "[terrain]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<DeferredTerrainLoader>();
    auto source = std::make_shared<PostLoadingTestDemSource>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    const auto texture = std::make_shared<PostLoadingTestTexture>(20);
    auto pending = source->loadDataAsync(tile, 0);
    loader->finish(0, texture);
    REQUIRE(pending.isReady());
    const auto result = pending.get();
    CHECK(result->status == LoaderStatus::OK);
    CHECK(result->data == texture);
    source->decode(tile, 1, texture);
    source->seedCurrent(tile, texture);
    CHECK(source->grid(tile) == nullptr);
}

TEST_CASE("Shared DEM ignores elevation from cancelled and superseded downloads", "[terrain]") {
    const bool finishOldFirst = GENERATE(false, true);
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<DeferredTerrainLoader>();
    auto source = std::make_shared<PostLoadingTestDemSource>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    auto oldTexture = std::make_shared<PostLoadingTestTexture>(10);
    auto newTexture = std::make_shared<PostLoadingTestTexture>(20);
    source->setRequest(tile, 1);
    auto oldFuture = source->loadDataAsync(tile, 0);
    source->cancelRequest(tile);
    source->setRequest(tile, 2);
    auto newFuture = source->loadDataAsync(tile, 0);
    auto finishOld = [&] {
        loader->finish(0, oldTexture);
        CHECK(oldFuture.get()->status == LoaderStatus::OK);
        source->decode(tile, 1, oldTexture);
    };
    if (finishOldFirst) {
        finishOld();
        source->seedCurrent(tile, newTexture);
        CHECK(source->grid(tile) == nullptr);
    }
    loader->finish(1, newTexture);
    CHECK(newFuture.get()->status == LoaderStatus::OK);
    source->decode(tile, 2, newTexture);
    if (!finishOldFirst) source->seedCurrent(tile, newTexture);
    REQUIRE(source->grid(tile));
    CHECK(source->grid(tile)->elevationAt(0) == 20);
    if (!finishOldFirst) finishOld();
    CHECK(source->grid(tile)->elevationAt(0) == 20);

    source->setRequest(tile, 3);
    auto cancelledFuture = source->loadDataAsync(tile, 0);
    source->cancelRequest(tile);
    loader->finish(2, oldTexture);
    CHECK(cancelledFuture.get()->status == LoaderStatus::OK);
    source->decode(tile, 3, oldTexture);
    CHECK(source->grid(tile)->elevationAt(0) == 20);
}

TEST_CASE("Shared DEM publication is independent of an imagery request failure", "[terrain]") {
    class TestImagerySource final : public Tiled2dMapRasterSource {
      public:
        using Tiled2dMapRasterSource::Tiled2dMapRasterSource;
        using Tiled2dMapRasterSource::loadDataAsync;
    };
    const bool elevationFirst = GENERATE(false, true);
    auto scheduler = std::make_shared<TestScheduler>();
    auto demLoader = std::make_shared<DeferredTerrainLoader>();
    auto imageryLoader = std::make_shared<DeferredTerrainLoader>();
    auto config = createTestLayerConfig();
    auto source = std::make_shared<PostLoadingTestDemSource>(
        config, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{demLoader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    auto imagery = std::make_shared<TestImagerySource>(
        MapConfig(CoordinateSystemFactory::getEpsg3857System()), config,
        CoordinateConversionHelperInterface::independentInstance(), scheduler,
        std::vector<std::shared_ptr<LoaderInterface>>{imageryLoader},
        WeakActor<Tiled2dMapRasterSourceListener>{}, 62, "imagery");
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    source->setRequest(tile, 1);
    auto pending = source->loadDataAsync(tile, 0);
    // Imagery's loader fails independently; there is no paired DEM/imagery request anymore.
    auto imagePending = imagery->loadDataAsync(tile, 0);
    auto texture = std::make_shared<PostLoadingTestTexture>(20);
    if (elevationFirst) demLoader->finish(0, texture);
    imageryLoader->requests[0]->setValue(
        TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER, "raster failure", nullptr));
    if (!elevationFirst) demLoader->finish(0, texture);
    REQUIRE(pending.isReady());
    CHECK(pending.get()->status == LoaderStatus::OK);
    CHECK(imagePending.get()->status == LoaderStatus::ERROR_OTHER);
    source->decode(tile, 1, texture);
    source->seedCurrent(tile, texture);
    REQUIRE(source->grid(tile));
    CHECK(source->grid(tile)->elevationAt(0) == 20);
}

TEST_CASE("DEM data loading decodes off-thread and preserves legacy loaders and failures", "[elevation-decode]") {
    struct Loader : NothingTextureTestLoader {
        LoaderStatus status = LoaderStatus::OK;
        int dataRequests = 0, textureRequests = 0;
        const std::shared_ptr<TextureHolderInterface> texture = std::make_shared<PostLoadingTestTexture>(20);
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &, const std::optional<std::string> &) override {
            ++dataRequests;
            djinni::Promise<DataLoaderResult> promise;
            promise.setValue(DataLoaderResult(djinni::DataRef(std::string("encoded")), "etag", status, "fixture", nullptr));
            return promise.getFuture();
        }
        djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
            ++textureRequests;
            djinni::Promise<TextureLoaderResult> promise;
            promise.setValue(TextureLoaderResult(texture, "etag", LoaderStatus::OK, std::nullopt, nullptr));
            return promise.getFuture();
        }
    };
    struct Decoder : StubGraphicsFactory {
        int calls = 0;
        std::shared_ptr<TextureHolderInterface> texture;
        std::shared_ptr<TextureHolderInterface> decodeTexture(const djinni::DataRef &data, bool retainCpuPixels) override {
            CHECK(retainCpuPixels);
            ++calls;
            CHECK(std::string(reinterpret_cast<const char *>(data.buf()), data.len()) == "encoded");
            return texture;
        }
    };
    const bool enabled = GENERATE(false, true);
    const bool decodingSupported = GENERATE(false, true);
    const bool validImage = GENERATE(false, true);
    auto loader = std::make_shared<Loader>();
    loader->status = GENERATE(LoaderStatus::OK, LoaderStatus::NOOP, LoaderStatus::ERROR_404);
    auto decoder = std::make_shared<Decoder>();
    decoder->textureDecoding = decodingSupported;
    decoder->texture = validImage ? loader->texture : nullptr;
    auto scheduler = std::make_shared<TestScheduler>();
    auto config = createTestLayerConfig();
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    auto demSource = std::make_shared<PostLoadingTestDemSource>(
        config, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader}, enabled ? decoder : nullptr);
    auto pending = demSource->loadDataAsync(tile, 0);
    CHECK(decoder->calls == 0); // Even an immediately cached response must decode on the scheduler.
    scheduler->drain();
    REQUIRE(pending.isReady());
    const auto result = pending.get();
    const bool dataFirst = enabled && decodingSupported;
    const bool usesDecoder = dataFirst && loader->status == LoaderStatus::OK;
    const bool legacy = !dataFirst || loader->status == LoaderStatus::NOOP || (usesDecoder && !validImage);
    CHECK(loader->dataRequests == (dataFirst ? 1 : 0));
    CHECK(loader->textureRequests == (legacy ? 1 : 0));
    CHECK(decoder->calls == (usesDecoder ? 1 : 0));
    CHECK(result->etag == "etag");
    CHECK(result->data == ((legacy || (usesDecoder && validImage)) ? loader->texture : nullptr));
    CHECK(result->status == (legacy ? LoaderStatus::OK : usesDecoder
        ? (validImage ? LoaderStatus::OK : LoaderStatus::ERROR_OTHER) : LoaderStatus::ERROR_404));
    if (dataFirst && loader->status == LoaderStatus::ERROR_404) CHECK(result->errorCode == "fixture");
}

TEST_CASE("DEM notifications retain decoded grids while their tiles are still loading", "[line][terrain]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto source = std::make_shared<PostLoadingTestDemSource>(createTestLayerConfig(), scheduler);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    const auto texture = std::make_shared<PostLoadingTestTexture>(20);
    source->setRequest(tile, 1);
    source->decode(tile, 1, texture);
    // A different tile completes and notifies listeners before this tile's didLoad.
    REQUIRE(source->getCurrentTiles().empty());
    source->seedCurrent(tile, texture);
    const auto tiles = source->getCurrentTiles();
    REQUIRE(tiles.size() == 1);
    REQUIRE(tiles.begin()->cpuElevationGrid);
    CHECK(tiles.begin()->cpuElevationGrid->elevationAt(0) == 20);
}

TEST_CASE("DEM post-loading does not publish a grid superseded during decoding") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto source = std::make_shared<PostLoadingTestDemSource>(createTestLayerConfig(), scheduler);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo tile{CoordinateSystemFactory::getEpsg3857System().bounds, 0, 0, 0, 0, 0};
    auto oldTexture = std::make_shared<PostLoadingTestTexture>(10);
    auto newTexture = std::make_shared<PostLoadingTestTexture>(20);
    source->setRequest(tile, 1);
    oldTexture->duringDecode = [&] {
        source->setRequest(tile, 2);
        source->decode(tile, 2, newTexture);
        source->seedCurrent(tile, newTexture);
    };
    source->decode(tile, 1, oldTexture);
    const auto tiles = source->getCurrentTiles();
    REQUIRE(tiles.size() == 1);
    REQUIRE(tiles.begin()->textureHolder == newTexture);
    REQUIRE(tiles.begin()->cpuElevationGrid);
    REQUIRE(tiles.begin()->cpuElevationGrid->elevationAt(0) == 20);
}

TEST_CASE("Tile selection ignores empty and non-finite bounds") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const auto origin = Coord(3857, 0, 0, 0);
    for (const auto &corner : {Coord(3857, 0, 0, 0), Coord(3857, 0, 10, 0), Coord(3857, 10, 0, 0),
                               Coord(3857, std::numeric_limits<double>::infinity(), 10, 0),
                               Coord(3857, 10, std::numeric_limits<double>::quiet_NaN(), 0)}) {
        source->onVisibleBoundsChanged(RectCoord(origin, corner), 0, 4371851);
        scheduler->drain();
        CHECK(source->getCurrentTiles().empty());
    }
    source->onVisibleBoundsChanged(RectCoord(Coord(3857, 409758, 6263475, 0), Coord(3857, 1390769, 5579492, 0)), 0, 4371851);
    scheduler->drain();
    CHECK_FALSE(source->getCurrentTiles().empty());
}

TEST_CASE("VectorTileSource") {
    auto layerConfig = createTestLayerConfig();
    auto scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<TestTiled2dMapVectorSource> source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    SECTION("basic rect") {
        auto rect = RectCoord(Coord(3857, 409758, 6263475, 0), Coord(3857, 1390769, 5579492, 0));
        source->onVisibleBoundsChanged(rect, 0, 4371851);
        scheduler->drain();

        auto tiles = source->getCurrentTiles();

        // ignore the rect for assertions
        RectCoord empty = rect;
        std::vector<Tiled2dMapTileInfo> expectedTiles = {{empty, 0, 0, 0, 0, 559082264}, {empty, 32, 22, 0, 6, 8735660},
                                                         {empty, 33, 21, 0, 6, 8735660}, {empty, 34, 23, 0, 6, 8735660},
                                                         {empty, 32, 21, 0, 6, 8735660}, {empty, 33, 23, 0, 6, 8735660},
                                                         {empty, 32, 23, 0, 6, 8735660}, {empty, 33, 22, 0, 6, 8735660},
                                                         {empty, 34, 21, 0, 6, 8735660}, {empty, 34, 22, 0, 6, 8735660}};

        REQUIRE_THAT(tiles, Catch::Matchers::UnorderedRangeEquals(expectedTiles));

        // for debugging
        // GeoJsonGenerator generator;
        // generator.addRect(rect, "#0000FF");
        // for (const auto& tile : tiles) {
        //     generator.addRect(tile.bounds, "#FF0000");
        // }
        // generator.printGeoJson();
    };
}

TEST_CASE("TileMaskBounds only reports an overlap when one is possible") {
    auto box = [](double minX, double minY, double maxX, double maxY) {
        TileMaskBounds b;
        b.add(minX, minY);
        b.add(maxX, maxY);
        return b;
    };

    // The mask short-circuit in updateTileMasks is only safe because a negative answer here means the
    // polygons provably cannot intersect.
    REQUIRE(box(0, 0, 10, 10).overlaps(box(5, 5, 15, 15)));
    REQUIRE_FALSE(box(0, 0, 10, 10).overlaps(box(11, 0, 20, 10)));
    REQUIRE_FALSE(box(0, 0, 10, 10).overlaps(box(0, 11, 10, 20)));

    // Touching edges must count as overlapping: that keeps the clip, which is the safe direction.
    REQUIRE(box(0, 0, 10, 10).overlaps(box(10, 10, 20, 20)));

    // Containment either way round.
    REQUIRE(box(0, 0, 10, 10).overlaps(box(2, 2, 3, 3)));
    REQUIRE(box(2, 2, 3, 3).overlaps(box(0, 0, 10, 10)));

    // An empty box (no points added, e.g. absent view bounds) never overlaps, matching gpc returning
    // an empty intersection against an empty polygon.
    REQUIRE_FALSE(TileMaskBounds{}.overlaps(box(0, 0, 10, 10)));
    REQUIRE_FALSE(box(0, 0, 10, 10).overlaps(TileMaskBounds{}));

    // Order of insertion must not matter.
    TileMaskBounds reversed;
    reversed.add(10, 10);
    reversed.add(0, 0);
    REQUIRE(reversed.overlaps(box(9, 9, 12, 12)));
    REQUIRE_FALSE(reversed.overlaps(box(11, 11, 12, 12)));
}

TEST_CASE("Tiled2dMapSource can force previous zoom levels to be retained") {
    auto layerConfig = createTestLayerConfig();
    auto zoomInfo = layerConfig->getZoomInfo();
    zoomInfo.maskTile = true;
    zoomInfo.numDrawPreviousLayers = 0;
    layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("mock",
                                                                  "test-data://tile/{z}/{x}/{y}",
                                                                  std::nullopt,
                                                                  zoomInfo,
                                                                  Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 20));
    layerConfig->setForceDrawPreviousLayers(true);

    auto scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<TestTiled2dMapVectorSource> source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    auto rect = CoordinateSystemFactory::getEpsg3857System().bounds;
    auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    source->onVisibleBoundsChanged(rect, 0, zoomLevelInfos[3].zoom);
    scheduler->drain();

    std::vector<Tiled2dMapVersionedTileInfo> readyTiles;
    for (const auto &tile : source->getCurrentTiles()) {
        readyTiles.emplace_back(tile, 0);
    }
    source->setTilesReady(readyTiles);

    const auto states = source->getCurrentTileStates();
    bool hasCurrentZoom = false;
    bool hasPreviousZoom = false;
    for (const auto &[tile, state] : states) {
        if (tile.zoomIdentifier == 3) {
            hasCurrentZoom = true;
            REQUIRE(state == TileState::VISIBLE);
        }
        if (tile.zoomIdentifier == 2) {
            hasPreviousZoom = true;
        }
    }

    REQUIRE(hasCurrentZoom);
    REQUIRE(hasPreviousZoom);
}

TEST_CASE("Tiled2dMapSource uses an availability provider instead of discovering absent tiles") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.maskTile = true;
    zoomInfo.numDrawPreviousLayers = 0;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 6));

    const int uniformMaxZoom = 5;
    const int deepRegionMaxX = 33;
    auto scheduler = std::make_shared<TestScheduler>();
    // The loader would happily serve every tile; only the provider knows the deep region is limited,
    // so any restriction visible in the result must have come from the provider.
    std::shared_ptr<TestTiled2dMapVectorSource> source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    int providerCalls = 0;
    source->setTileAvailabilityProvider([&](const Tiled2dMapTileInfo &tile) -> std::optional<bool> {
        providerCalls++;
        return tile.zoomIdentifier <= uniformMaxZoom || tile.x <= deepRegionMaxX;
    });

    auto rect = RectCoord(Coord(3857, 409758, 6263475, 0), Coord(3857, 1390769, 5579492, 0));
    source->onVisibleBoundsChanged(rect, 0, 4371851);
    scheduler->drain();

    std::vector<Tiled2dMapVersionedTileInfo> readyTiles;
    for (const auto &tile : source->getCurrentTiles()) {
        readyTiles.emplace_back(tile, 0);
    }
    source->setTilesReady(readyTiles);

    REQUIRE(providerCalls > 0);

    bool hasDeepTiles = false;
    bool hasPromotedFallback = false;
    for (const auto &[tile, state] : source->getCurrentTileStates()) {
        if (tile.zoomIdentifier == 6) {
            REQUIRE(tile.x <= deepRegionMaxX);
            hasDeepTiles = true;
        }
        if (tile.zoomIdentifier == 5) {
            hasPromotedFallback = true;
        }
    }
    REQUIRE(hasDeepTiles);
    REQUIRE(hasPromotedFallback);

    // Nothing was ever requested and rejected, so no tile is recorded as absent.
    REQUIRE(source->isReadyToRenderOffscreen() != LayerReadyState::ERROR);
}

TEST_CASE("A tile straddling the edge of a deep region is kept for the children that are absent") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.maskTile = true;
    zoomInfo.numDrawPreviousLayers = 0;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 6));

    auto scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<TestTiled2dMapVectorSource> source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    // The cut falls inside the z5 tile x == 16: its children are z6 x == 32 (available) and
    // x == 33 (absent). The parent must still be kept - it is the only cover x == 33 will get.
    source->setTileAvailabilityProvider([](const Tiled2dMapTileInfo &tile) -> std::optional<bool> {
        return tile.zoomIdentifier <= 5 || tile.x <= 32;
    });

    auto rect = RectCoord(Coord(3857, 409758, 6263475, 0), Coord(3857, 1390769, 5579492, 0));
    source->onVisibleBoundsChanged(rect, 0, 4371851);
    scheduler->drain();

    bool hasStraddlingParent = false;
    for (const auto &[tile, state] : source->getCurrentTileStates()) {
        if (tile.zoomIdentifier == 5 && tile.x == 16) {
            hasStraddlingParent = true;
        }
    }
    REQUIRE(hasStraddlingParent);
}

namespace {

/// Builds a TAV body: west half of the world available to z6, east half only to z4.
std::string splitWorldTav(int32_t crs = 3857) {
    std::vector<int> bits;
    auto put = [&](uint32_t value, int n) {
        for (int i = n - 1; i >= 0; i--) {
            bits.push_back((value >> i) & 1);
        }
    };
    put(0b10, 2);             // root mixed
    put(0b01, 2); put(6, 5);  // (0,0) north-west, deep
    put(0b01, 2); put(4, 5);  // (1,0) north-east, shallow
    put(0b01, 2); put(6, 5);  // (0,1) south-west, deep
    put(0b01, 2); put(4, 5);  // (1,1) south-east, shallow

    std::string out = "TAV1";
    out.push_back(0);
    out.push_back(6);
    out.push_back(0);
    out.push_back(0);
    // crs, little endian: which tile scheme these synthetic tiles are in
    const auto c = static_cast<uint32_t>(crs);
    out.push_back(static_cast<char>(c & 0xFF));
    out.push_back(static_cast<char>((c >> 8) & 0xFF));
    out.push_back(static_cast<char>((c >> 16) & 0xFF));
    out.push_back(static_cast<char>((c >> 24) & 0xFF));
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t byte = 0;
        size_t n = 0;
        for (; n < 8 && i + n < bits.size(); n++) {
            byte = static_cast<uint8_t>((byte << 1) | bits[i + n]);
        }
        out.push_back(static_cast<char>(byte << (8 - n)));
    }
    return out;
}

} // namespace

TEST_CASE("Tiled2dMapSource takes its availability from a TAV file") {
    // The path a layer built in code uses: parse the bytes, hand the index to the source, and the
    // source stops enumerating what the file says is not there.
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.maskTile = true;
    zoomInfo.numDrawPreviousLayers = 0;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 6));

    const auto body = splitWorldTav();
    auto index = TavIndexInterface::parse(::djinni::DataRef(body));
    REQUIRE(index != nullptr);
    CHECK(index->maxZoom() == 6);

    auto scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<TestTiled2dMapVectorSource> source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->setTileAvailability(index);

    // Straddles the prime meridian, so both halves of the world are in view at once.
    auto rect = RectCoord(Coord(3857, -1000000, 6000000, 0), Coord(3857, 1000000, 5000000, 0));
    source->onVisibleBoundsChanged(rect, 0, 4371851);
    scheduler->drain();

    bool sawDeepWest = false;
    for (const auto &[tile, state] : source->getCurrentTileStates()) {
        if (tile.zoomIdentifier == 6) {
            // z6 has 64 columns; the west half of the world is x < 32.
            REQUIRE(tile.x < 32);
            sawDeepWest = true;
        }
    }
    REQUIRE(sawDeepWest);
}

TEST_CASE("Tiled2dMapRasterSource crossfades previous black-white zoom tiles to grey") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.numDrawPreviousLayers = 1;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 20));
    layerConfig->setForceDrawPreviousLayers(true);
    layerConfig->setCrossfadeDrawPreviousLayers(true);

    auto source = TestTiled2dMapRasterSource(layerConfig);
    const auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    const auto previousTile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 4,
                                                int(zoomLevelInfos[4].zoom));
    const auto currentTile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 5,
                                               int(zoomLevelInfos[5].zoom));

    source.seedCrossfadeTiles(previousTile, currentTile, 0.75);
    source.updateZoomLevelFadesForTest();

    const auto &fades = source.fadeInfos();
    REQUIRE(fades.at(previousTile).debugRole == Tiled2dMapTileFadeDebugRole::FallbackCrossfade);
    REQUIRE(fades.at(previousTile).baseStartAlpha == Catch::Approx(1.0f));
    REQUIRE(fades.at(previousTile).overlayStartAlpha == Catch::Approx(0.0f));
    REQUIRE(fades.at(currentTile).debugRole == Tiled2dMapTileFadeDebugRole::CurrentCrossfade);
    REQUIRE(fades.at(currentTile).baseStartAlpha == Catch::Approx(0.0f));
    REQUIRE(fades.at(currentTile).overlayStartAlpha == Catch::Approx(0.5f));

    const int evenZoomWhite = 255;
    const int oddZoomBlack = 0;
    const int renderedChannel = static_cast<int>(std::lround(
        evenZoomWhite * (1.0f - fades.at(currentTile).overlayStartAlpha) +
        oddZoomBlack * fades.at(currentTile).overlayStartAlpha));
    REQUIRE(renderedChannel == 128);
}

TEST_CASE("Tiled2dMapRasterSource exports crossfade fallback before current tiles") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.numDrawPreviousLayers = 1;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 20));
    layerConfig->setForceDrawPreviousLayers(true);
    layerConfig->setCrossfadeDrawPreviousLayers(true);

    auto source = TestTiled2dMapRasterSource(layerConfig);
    const auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    const auto previousTile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 4,
                                                int(zoomLevelInfos[4].zoom));
    const auto currentTile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 5,
                                               int(zoomLevelInfos[5].zoom));

    source.seedCrossfadeTiles(previousTile, currentTile, 0.75);
    source.updateZoomLevelFadesForTest();

    const auto tiles = source.getCurrentTiles();
    REQUIRE(tiles.size() == 2);
    REQUIRE(tiles.begin()->tileInfo.tileInfo == previousTile);
    REQUIRE((tiles.begin() + 1)->tileInfo.tileInfo == currentTile);
}

TEST_CASE("Tiled2dMapRasterSource keeps crossfade visible while a sibling enters setup") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.maskTile = false;
    zoomInfo.numDrawPreviousLayers = 1;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 20));
    layerConfig->setForceDrawPreviousLayers(true);
    layerConfig->setCrossfadeDrawPreviousLayers(true);

    TestTiled2dMapRasterSource source(layerConfig);
    const auto levels = layerConfig->getZoomLevelInfos();
    const Tiled2dMapTileInfo parent(RectCoord(Coord(3857, 0, 2, 0), Coord(3857, 2, 0, 0)),
                                  0, 0, 0, 4, int(levels[4].zoom));
    const Tiled2dMapTileInfo child(RectCoord(Coord(3857, 0, 2, 0), Coord(3857, 1, 1, 0)),
                                 0, 0, 0, 5, int(levels[5].zoom));
    const Tiled2dMapTileInfo sibling(RectCoord(Coord(3857, 1, 2, 0), Coord(3857, 2, 1, 0)),
                                   1, 0, 0, 5, int(levels[5].zoom));

    source.seedCrossfadeTiles(parent, child, 0.75);
    source.updateZoomLevelFadesForTest();
    REQUIRE(source.fadeInfos().at(child).overlayStartAlpha == Catch::Approx(0.5f));

    source.addPendingCrossfadeTile(sibling, 0.75);
    source.updateZoomLevelFadesForTest();
    REQUIRE(source.fadeInfos().at(parent).baseStartAlpha == Catch::Approx(1.0f));
    REQUIRE(source.fadeInfos().at(sibling).overlayStartAlpha == Catch::Approx(0.0f));
    REQUIRE(source.fadeInfos().at(child).overlayStartAlpha == Catch::Approx(0.5f));

    source.setTileReady(Tiled2dMapVersionedTileInfo(sibling, 0));
    REQUIRE(source.fadeInfos().at(parent).baseStartAlpha == Catch::Approx(1.0f));
    REQUIRE(source.fadeInfos().at(child).overlayStartAlpha == Catch::Approx(0.5f));
    REQUIRE(source.fadeInfos().at(sibling).overlayStartAlpha == Catch::Approx(0.5f));
}

TEST_CASE("Tiled2dMapSource keeps crossfade progress when raster zoom adapts to screen density") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = true;
    zoomInfo.numDrawPreviousLayers = 1;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 20));
    layerConfig->setForceDrawPreviousLayers(true);
    layerConfig->setCrossfadeDrawPreviousLayers(true);

    const auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    for (const float screenDensityPpi : {160.0f, 460.0f}) {
        INFO("screenDensityPpi=" << screenDensityPpi);
        auto scheduler = std::make_shared<TestScheduler>();
        auto source = std::make_shared<TestTiled2dMapVectorSource>(
            layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()}, screenDensityPpi);
        source->mailbox = std::make_shared<Mailbox>(scheduler);

        const double screenScaleFactor = screenDensityPpi / (0.0254 / 0.00028);
        const double intermediateVisualZoom = ((zoomLevelInfos[4].zoom + zoomLevelInfos[5].zoom) / 2.0) * screenScaleFactor;
        source->onVisibleBoundsChanged(CoordinateSystemFactory::getEpsg3857System().bounds, 0, intermediateVisualZoom);
        scheduler->drain();

        bool foundAdaptedCurrentTile = false;
        for (const auto &tile : source->getCurrentTiles()) {
            if (tile.zoomIdentifier == 4) {
                foundAdaptedCurrentTile = true;
                REQUIRE(tile.precisionMetric == Catch::Approx(0.75));
            }
        }
        REQUIRE(foundAdaptedCurrentTile);
    }
}

TEST_CASE("Tiled2dMapRasterSource exposes adapted crossfade fade info") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = true;
    zoomInfo.numDrawPreviousLayers = 1;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 20));
    layerConfig->setForceDrawPreviousLayers(true);
    layerConfig->setCrossfadeDrawPreviousLayers(true);

    const auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    for (const float screenDensityPpi : {160.0f, 460.0f}) {
        INFO("screenDensityPpi=" << screenDensityPpi);
        auto scheduler = std::make_shared<TestScheduler>();
        auto source = std::make_shared<TestTiled2dMapRasterSource>(
            layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTextureTestLoader>()}, screenDensityPpi);
        source->mailbox = std::make_shared<Mailbox>(scheduler);

        const double screenScaleFactor = screenDensityPpi / (0.0254 / 0.00028);
        const double intermediateVisualZoom = ((zoomLevelInfos[4].zoom + zoomLevelInfos[5].zoom) / 2.0) * screenScaleFactor;
        source->onVisibleBoundsChanged(CoordinateSystemFactory::getEpsg3857System().bounds, 0, intermediateVisualZoom);
        scheduler->drain();

        std::vector<Tiled2dMapVersionedTileInfo> readyTiles;
        for (const auto &tile : source->getCurrentTiles()) {
            readyTiles.push_back(tile.tileInfo);
        }
        source->setTilesReady(readyTiles);

        bool foundAdaptedCurrentTile = false;
        for (const auto &tile : source->getCurrentTiles()) {
            if (tile.tileInfo.tileInfo.zoomIdentifier == 4) {
                foundAdaptedCurrentTile = true;
                REQUIRE(tile.zoomLevelFadeInfo.debugRole == Tiled2dMapTileFadeDebugRole::CurrentCrossfade);
                REQUIRE(tile.zoomLevelFadeInfo.overlayStartAlpha == Catch::Approx(0.5f));
            }
        }
        REQUIRE(foundAdaptedCurrentTile);
    }
}

static std::unordered_map<std::string, std::string> generateDummyData(const std::vector<Tiled2dMapTileInfo> &tiles,
                                                                      Tiled2dMapLayerConfig &layerConfig, std::string dataPrefix) {
    std::unordered_map<std::string, std::string> data;
    for (auto &tile : tiles) {
        std::string url = layerConfig.getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier);
        data.emplace(url, dataPrefix + url);
    }
    return data;
}

static std::vector<Tiled2dMapTileInfo> generateSyntheticTiles(size_t tileCount) {
    std::vector<Tiled2dMapTileInfo> tiles;
    tiles.reserve(tileCount);

    const int zoomIdentifier = 10;
    const int zoomLevel = 10;
    const int side = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(tileCount))));
    const double tileSize = 1.0;

    for (size_t i = 0; i < tileCount; i++) {
        const int x = static_cast<int>(i % side);
        const int y = static_cast<int>(i / side);
        const Coord topLeft(3857, x * tileSize, y * tileSize, 0);
        const Coord bottomRight(3857, (x + 1) * tileSize, (y + 1) * tileSize, 0);
        Tiled2dMapTileInfo tile(RectCoord(topLeft, bottomRight), x, y, 0, zoomIdentifier, zoomLevel);
        tiles.push_back(tile);
    }

    return tiles;
}

static std::vector<VisibleTilesLayer> generateSyntheticTilePyramid(size_t tileCount) {
    VisibleTilesLayer layer(0, 0);
    auto tiles = generateSyntheticTiles(tileCount);

    for (size_t i = 0; i < tiles.size(); i++) {
        layer.visibleTiles.insert(PrioritizedTiled2dMapTileInfo(tiles[i], static_cast<int>(i % 1024)));
    }

    return {layer};
}

TEST_CASE("Tiled2dMapSource scheduler benchmark", "[!benchmark]") {
    auto layerConfig = createTestLayerConfig();
    const auto pyramid = generateSyntheticTilePyramid(4096);
    const auto drainTiles = generateSyntheticTiles(16384);

    BENCHMARK_ADVANCED("visible tile queue update, 4096 tiles")(Catch::Benchmark::Chronometer meter) {
        meter.measure([&] {
            auto scheduler = std::make_shared<TestScheduler>();
            auto loader = std::make_shared<BlockingTestLoader>(std::unordered_map<std::string, std::string>{});
            auto source = std::make_shared<TestTiled2dMapVectorSource>(layerConfig, scheduler,
                                                                       std::vector<std::shared_ptr<LoaderInterface>>{loader});
            source->mailbox = std::make_shared<Mailbox>(scheduler);
            source->onVisibleTilesChangedForTest(pyramid, false);
            return source->numLoadingOrQueued();
        });
    };

    // Same selection pass, but with a declared-availability provider attached, so the cost of the
    // per-tile availability question is visible next to the baseline above.
    BENCHMARK_ADVANCED("visible tile queue update, 4096 tiles, availability provider")(
        Catch::Benchmark::Chronometer meter) {
        meter.measure([&] {
            auto scheduler = std::make_shared<TestScheduler>();
            auto loader = std::make_shared<BlockingTestLoader>(std::unordered_map<std::string, std::string>{});
            auto source = std::make_shared<TestTiled2dMapVectorSource>(layerConfig, scheduler,
                                                                       std::vector<std::shared_ptr<LoaderInterface>>{loader});
            source->mailbox = std::make_shared<Mailbox>(scheduler);
            // Shaped like applyDeclaredAvailability: global max zoom plus one deeper region.
            source->setTileAvailabilityProvider([](const Tiled2dMapTileInfo &tile) -> std::optional<bool> {
                if (tile.zoomIdentifier <= 8) {
                    return true;
                }
                const double minX = std::min(tile.bounds.topLeft.x, tile.bounds.bottomRight.x);
                const double maxX = std::max(tile.bounds.topLeft.x, tile.bounds.bottomRight.x);
                return maxX >= 500000.0 && minX <= 1200000.0;
            });
            source->onVisibleTilesChangedForTest(pyramid, false);
            return source->numLoadingOrQueued();
        });
    };

    BENCHMARK_ADVANCED("queue drain old vector erase-front, 16384 tiles")(Catch::Benchmark::Chronometer meter) {
        meter.measure([&] {
            auto queue = drainTiles;
            size_t drained = 0;
            while (!queue.empty()) {
                drained += static_cast<size_t>(queue.front().x);
                queue.erase(queue.begin());
            }
            return drained;
        });
    };

    BENCHMARK_ADVANCED("queue drain deque pop-front, 16384 tiles")(Catch::Benchmark::Chronometer meter) {
        meter.measure([&] {
            std::deque<Tiled2dMapTileInfo> queue(drainTiles.begin(), drainTiles.end());
            size_t drained = 0;
            while (!queue.empty()) {
                drained += static_cast<size_t>(queue.front().x);
                queue.pop_front();
            }
            return drained;
        });
    };
}

/**
 * Test that loading tiles from a fallback "remote" loader does not block a primary "local" loader.
 * "local" loads here are simmulated to return immediately, while "remote"
 * loads are slower than -- the first remote load returns after the last local
 * load.
 * This test is repeated for different number of total tiles (zoom level) and fraction of local tiles, via Catch GENERATE.
 */
TEST_CASE("Tiled2dMapSource slow fallback does not block local loads") {

    auto layerConfig = createTestLayerConfig();

    // Load the entire world.
    auto rect = CoordinateSystemFactory::getEpsg3857System().bounds;
    auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    // Try with different zoom levels; that's 1, 16, 256 or 1024 tiles
    const int z = GENERATE(0, 2, 4, 5);

    // level 0 is always loaded too
    std::vector<Tiled2dMapTileInfo> expectedTiles = {{rect, 0, 0, 0, 0, int(zoomLevelInfos[0].zoom)}};
    if (z > 0) {
        assert(zoomLevelInfos[z].zoomLevelIdentifier == z);
        for (int x = 0; x < zoomLevelInfos[z].numTilesX; x++) {
            for (int y = 0; y < zoomLevelInfos[z].numTilesY; y++) {
                expectedTiles.push_back({rect, x, y, 0, z, int(zoomLevelInfos[z].zoom)});
            }
        }
    }

    // This test runs multiple times, with different number of local tiles.
    size_t numExpectedTiles = expectedTiles.size();
    size_t numLocalTiles = GENERATE_COPY(size_t(0), numExpectedTiles, take(4, random(size_t(1), numExpectedTiles)));
    std::vector<Tiled2dMapTileInfo> localTiles;
    std::vector<Tiled2dMapTileInfo> remoteTiles;
    {
        std::vector<Tiled2dMapTileInfo> shuffledTiles = expectedTiles;
        std::mt19937 g{Catch::getSeed()};
        std::shuffle(shuffledTiles.begin(), shuffledTiles.end(), g);
        localTiles.insert(localTiles.end(), shuffledTiles.begin(), shuffledTiles.begin() + numLocalTiles);
        remoteTiles.insert(remoteTiles.end(), shuffledTiles.begin() + numLocalTiles, shuffledTiles.end());
    }

    std::unordered_map<std::string, std::string> localData = generateDummyData(localTiles, *layerConfig, "local data ");
    std::unordered_map<std::string, std::string> remoteData = generateDummyData(remoteTiles, *layerConfig, "remote data ");
    auto localLoader = std::make_shared<BlockingTestLoader>(localData);
    auto remoteLoader = std::make_shared<BlockingTestLoader>(remoteData);

    auto scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<TestTiled2dMapVectorSource> source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{localLoader, remoteLoader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    source->onVisibleBoundsChanged(rect, 0, zoomLevelInfos[z].zoom);

    // Complete all "local" loads
    scheduler->drain();
    CAPTURE(z);
    REQUIRE(source->numLoadingOrQueued() == expectedTiles.size());
    while (localLoader->unblockAll()) {
        scheduler->drain();
    }

    // These checks will fail if any local loads are blocked by concurrent remote loads.
    auto loadedTileData = source->getCurrentTileUrlsAndData();
    REQUIRE(loadedTileData.size() == localTiles.size());
    REQUIRE_THAT(loadedTileData, Catch::Matchers::UnorderedRangeEquals(localData));
    REQUIRE(source->numLoadingOrQueued() == expectedTiles.size() - localTiles.size());

    // Minutes later ;) Load all the rest...
    scheduler->drain();
    while (localLoader->unblockAll() || remoteLoader->unblockAll()) {
        scheduler->drain();
    }

    std::unordered_map<std::string, std::string> allData{remoteData};
    allData.insert(localData.begin(), localData.end());

    loadedTileData = source->getCurrentTileUrlsAndData();
    REQUIRE(loadedTileData.size() == expectedTiles.size());
    REQUIRE_THAT(loadedTileData, Catch::Matchers::UnorderedRangeEquals(allData));
}

TEST_CASE("Tiled2dMapSource error load retry") {
    auto layerConfig = createTestLayerConfig();

    // Load the entire world at zoom level 3
    auto rect = CoordinateSystemFactory::getEpsg3857System().bounds;
    auto zoomLevelInfos = layerConfig->getZoomLevelInfos();
    const int z = 3;
    std::vector<Tiled2dMapTileInfo> expectedTiles = {{rect, 0, 0, 0, 0, int(zoomLevelInfos[0].zoom)}};
    for (int x = 0; x < zoomLevelInfos[z].numTilesX; x++) {
        for (int y = 0; y < zoomLevelInfos[z].numTilesY; y++) {
            expectedTiles.push_back({rect, x, y, 0, z, int(zoomLevelInfos[z].zoom)});
        }
    }
    REQUIRE(expectedTiles.size() == 64 + 1); // sanity check

    auto loader = std::make_shared<BlockingTestLoader>(generateDummyData(expectedTiles, *layerConfig, "dummy data "));

    auto scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<TestTiled2dMapVectorSource> source =
        std::make_shared<TestTiled2dMapVectorSource>(layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->mailbox = std::make_shared<Mailbox>(scheduler);

    source->onVisibleBoundsChanged(rect, 0, zoomLevelInfos[z].zoom);

    // Let all requests fail
    loader->setErrorRate(1.f);
    while (scheduler->drainUntil(0), loader->unblockAll()) {
    }
    REQUIRE(source->getCurrentTiles().size() == 0);
    REQUIRE(source->numLoadingOrQueued() == 0);

    auto prevTileErrorInfo = source->getErrorTiles().at(0);
    CHECK(prevTileErrorInfo.size() == expectedTiles.size());
    for (auto &[tile, errorInfo] : prevTileErrorInfo) {
        CHECK(errorInfo.delay == source->waitTimeAfterRetry(0));
    }

    // Now change the camera viewport so we should get a different tile pyramid.
    RectCoord west = rect;
    west.bottomRight.x = 0.f; // only keep left half of world.
    std::vector<Tiled2dMapTileInfo> expectedTilesWest;
    for (auto tile : expectedTiles) {
        if (tile.x <= zoomLevelInfos[z].numTilesX / 2) {
            expectedTilesWest.push_back(tile);
        }
    }
    source->onVisibleBoundsChanged(west, 0, zoomLevelInfos[z].zoom);

    // Check that the tiles have kept their error state across the tile pyramid change:
    REQUIRE(source->numLoadingOrQueued() == 0); // Tiles are not yet loading (instead delayed retry)
    {
        auto errorTiles = source->getErrorTiles().at(0);
        CHECK(errorTiles.size() == expectedTilesWest.size());
        for (auto &[tile, errorInfo] : errorTiles) {
            auto prevErrorInfo = prevTileErrorInfo[tile];
            CHECK(errorInfo.delay == prevErrorInfo.delay);
            CHECK(errorInfo.lastLoad == prevErrorInfo.lastLoad);
        }
    }

    // Once loader recovers, loads succeed
    loader->setErrorRate(0.f);
    source->forceReload();
    while (scheduler->drain(), loader->unblockAll()) {
    }

    REQUIRE_THAT(source->getCurrentTiles(), Catch::Matchers::UnorderedRangeEquals(expectedTilesWest));
    REQUIRE(source->numLoadingOrQueued() == 0);
}

namespace {



class CapturingCameraListener final : public MapCameraListenerInterface {
  public:
    void onVisibleBoundsChanged(const RectCoord &, double) override {}
    void onRotationChanged(float angle) override { rotations.push_back(angle); }
    void onMapInteraction() override { ++interactions; }
    void onCameraChange(const std::vector<float> &, const std::vector<float> &projectionMatrix, const Vec3D &, float, float,
                        float, float, float, const Coord &, float) override {
        projection = projectionMatrix;
    }

    int interactions = 0;
    std::vector<float> projection;
    std::vector<float> rotations;
};

class CameraTestTextureHolder final : public TextureHolderInterface {
  public:
    int32_t getImageWidth() override { return 1; }
    int32_t getImageHeight() override { return 1; }
    int32_t getTextureWidth() override { return 1; }
    int32_t getTextureHeight() override { return 1; }
    int32_t attachToGraphics() override { return 0; }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getTextureRgbaBytes() override { return djinni::DataRef(size_t(0)); }
    void clearFromGraphics() override {}
};

TEST_CASE("Repeated preparation replaces queued render passes") {
    class Layer final : public LayerInterface {
    public:
        LayerReadyState ready = LayerReadyState::READY;
        std::vector<std::shared_ptr<RenderPassInterface>> passes;
        void setMaskingObject(const std::shared_ptr<MaskingObjectInterface> &) override {}
        void update() override {}
        std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override { return passes; }
        std::vector<std::shared_ptr<ComputePassInterface>> buildComputePasses() override { return {}; }
        void onAdded(const std::shared_ptr<MapInterface> &, int32_t) override {}
        void onRemoved() override {}
        void pause() override {}
        void resume() override {}
        void hide() override {}
        void show() override {}
        void setAlpha(float) override {}
        float getAlpha() override { return 1; }
        void setScissorRect(const std::optional<RectI> &) override {}
        LayerReadyState isReadyToRenderOffscreen() override { return ready; }
        void enableAnimations(bool) override {}
        void setErrorManager(const std::shared_ptr<ErrorManager> &) override {}
        void forceReload() override {}
        void setPrimaryRenderTarget(const std::shared_ptr<RenderTargetInterface> &) override {}
    };
    auto scheduler = std::make_shared<TestScheduler>();
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    auto terrain = std::make_shared<Layer>();
    auto peaks = std::make_shared<Layer>();
    auto pass = std::make_shared<RenderPass>(RenderPassConfig(0, false, nullptr, 0, 0, 0, 0),
                                           std::vector<std::shared_ptr<RenderObjectInterface>>{});
    pass->setRequiresDepthTexture(true);
    peaks->passes.push_back(pass);
    map->addLayer(terrain);
    map->addLayer(peaks);
    scheduler->drain();
    map->resume();

    map->prepare();
    map->drawFrame();
    REQUIRE(context->depthCaptures == 1);

    // Repeated readiness polling replaces the previous queues, including removed passes.
    map->prepare();
    peaks->passes.clear();
    map->prepare();
    map->drawFrame();
    CHECK(context->depthCaptures == 1);
}

TEST_CASE("CPU elevation sampling matches normalized linear texture coordinates") {
    CpuElevationGrid grid{{0.0f, 10.0f}, 2, 1};

    CHECK(grid.sample(0.25, 0.5) == Catch::Approx(0.0f));
    CHECK(grid.sample(0.5, 0.5) == Catch::Approx(5.0f));
    CHECK(grid.sample(0.75, 0.5) == Catch::Approx(10.0f));
}

static std::shared_ptr<Tiled2dMapElevationProvider>
makeCameraElevationProvider(const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                            std::optional<double> elevationMeters) {
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(conversionHelper, 1.0, RasterDemEncoding::TERRARIUM);
    if (!elevationMeters) {
        return provider;
    }

    constexpr double earthRadiusMeters = 6378137.0;
    auto grid = std::make_shared<CpuElevationGrid>(
        std::vector<float>{static_cast<float>(*elevationMeters / earthRadiusMeters)}, 1, 1);

    const auto bounds = RectCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0.0),
                                  Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, -90.0, 0.0));
    const auto tile = Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0);
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(tile, 1), std::make_shared<CameraTestTextureHolder>(), {},
                                          TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    return provider;
}

TEST_CASE("LineLayer refreshes geometry when terrain loads, changes and is removed", "[line][terrain]") {
    struct Sink final : LineGroup2dInterface, GraphicsObjectInterface, std::enable_shared_from_this<Sink> {
        std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return nullptr; }
        void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &) override {}
        bool draped = false, ready = false;
        int uploads = 0;
        double altitude = 0;
        std::vector<PackedLineVertex3d> vertices;
        void setLines(const OwnedBytes &vertices, const OwnedBytes &indices, const Vec3D &origin, bool) override {
            auto [data, size] = OwnedBytesHelper::toUniquePtr<PackedLineVertex3d>(vertices);
            if (indices.bytesPerElement == 2) OwnedBytesHelper::toUniquePtr<uint16_t>(indices);
            else OwnedBytesHelper::toUniquePtr<uint32_t>(indices);
            REQUIRE(size >= 1);
            this->vertices.assign(data.get(), data.get() + size);
            CHECK(Vec3DHelper::length(origin) == Catch::Approx(1.0).margin(1e-12));
            altitude = (Vec3DHelper::length(Vec3D(data->position[0] + origin.x, data->position[1] + origin.y, data->position[2] + origin.z)) - 1.0) * 6378137.0;
            ++uploads;
            ready = false;
        }
        void setTerrainDraped(bool value) override { draped = value; }
        void setTerrainDisplacement(bool, float) override {}
        std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return shared_from_this(); }
        bool isReady() override { return ready; }
        void setup(const std::shared_ptr<RenderingContextInterface> &) override { ready = true; }
        void clear() override { ready = false; }
        void pause() override { ready = false; }
        void resume(const std::shared_ptr<RenderingContextInterface> &context) override { setup(context); }
        void setIsInverseMasked(bool) override {}
        void setDebugLabel(const std::string &) override {}
        void render(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &, int64_t, int64_t,
                    const Vec3D &, bool, double, bool) override {}
    };
    struct Shader final : LineGroupShaderInterface {
        void setStyles(const SharedBytes &) override {}
        void setGradient(const SharedBytes &) override {}
        void setLineTrim(const SharedBytes &) override {}
        void setDashingScaleFactor(float) override {}
        std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override { return nullptr; }
    };
    struct Layer final : LineLayer {
        void insert(const std::shared_ptr<LineInfoInterface> &info, const std::shared_ptr<Line2dLayerObject> &object) {
            lines.emplace_back(info, object);
        }
    };
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                           std::make_shared<TestScheduler>(), 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    auto sink = std::make_shared<Sink>();
    auto object = std::make_shared<Line2dLayerObject>(map->getCoordinateConverterHelper(), sink, std::make_shared<Shader>(), true);
    const ColorStateList color(Color(1, 0, 0, 1), Color(1, 0, 0, 1));
    const LineStyle style(color, color, 1, 0, SizeType::SCREEN_PIXEL, 5, 0, {}, 0, 0, LineCapType::BUTT, LineJoinType::MITER, 0, false, 1);
    std::vector<Coord> coordinates{Coord(4326, 11.746939, 46.660513, 25), Coord(4326, 11.756939, 46.660513, 25)};
    const bool unitSphereInput = GENERATE(false, true);
    CAPTURE(unitSphereInput);
    if (unitSphereInput) {
        for (auto &coordinate : coordinates) {
            coordinate = map->getCoordinateConverterHelper()->convertToRenderSystem(coordinate);
        }
    }
    auto info = LineFactory::createLine("terrain", coordinates, style);
    object->setPositions(coordinates);
    CHECK(sink->altitude == Catch::Approx(25).margin(.001));
    auto layer = std::make_shared<Layer>();
    layer->setLayerClickable(false);
    layer->onAdded(map, 0);
    layer->insert(info, object);
    layer->update();
    CHECK_FALSE(sink->draped);
    CHECK(sink->altitude == Catch::Approx(25).margin(.001));
    auto provider = makeCameraElevationProvider(map->getCoordinateConverterHelper(), 100);
    camera->setTerrainElevationProvider(provider);
    layer->update();
    CHECK(sink->draped);
    CHECK(sink->ready);
    CHECK(sink->altitude == Catch::Approx(125).margin(.001));
    const int uploads = sink->uploads;
    layer->update();
    CHECK(sink->uploads == uploads);
    auto localProvider = makeCameraElevationProvider(map->getCoordinateConverterHelper(), std::nullopt);
    camera->setTerrainElevationProvider(localProvider);
    auto publishLocalTile = [&](const RectCoord &bounds, double height) {
        const auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{static_cast<float>(height / 6378137.0)}, 1, 1});
        const Tiled2dMapTileInfo tile(bounds, 0, 0, 0, 1, 0);
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(tile, 1), std::make_shared<CameraTestTextureHolder>(), {},
                                            TileState::VISIBLE, 1, nullptr, grid));
        localProvider->onTilesUpdated(tiles);
        layer->update();
    };
    auto otherSink = std::make_shared<Sink>();
    auto otherObject = std::make_shared<Line2dLayerObject>(map->getCoordinateConverterHelper(), otherSink, std::make_shared<Shader>(), true);
    auto otherInfo = LineFactory::createLine("other", {Coord(4326, 30.2, 49.5, 25), Coord(4326, 30.3, 49.5, 25)}, style);
    otherObject->setPositions(otherInfo->getCoordinates(), camera->terrainElevationTiles());
    layer->insert(otherInfo, otherObject);
    const RectCoord distant(Coord(4326, 30, 50, 0), Coord(4326, 31, 49, 0));
    publishLocalTile(distant, 200);
    CHECK(sink->uploads == uploads);
    CHECK(otherSink->altitude == Catch::Approx(225).margin(.001));
    publishLocalTile(distant, 400);
    CHECK(sink->uploads == uploads);
    CHECK(otherSink->altitude == Catch::Approx(425).margin(.001));
    localProvider->onTilesUpdated({});
    layer->update();
    CHECK(sink->uploads == uploads);

    // This tile intersects the middle of the segment, but contains neither endpoint.
    const RectCoord crossing(Coord(4326, 11.750, 46.661, 0), Coord(4326, 11.751, 46.660, 0));
    publishLocalTile(crossing, 200);
    CHECK(sink->uploads == uploads + 1);
    publishLocalTile(crossing, 400);
    CHECK(sink->uploads == uploads + 2);
    localProvider->onTilesUpdated({});
    layer->update();
    CHECK(sink->uploads == uploads + 3);
    camera->clearTerrainElevationProvider(localProvider);
    layer->update();
    CHECK(sink->uploads == uploads + 3);
    auto replacement = makeCameraElevationProvider(map->getCoordinateConverterHelper(), 300);
    camera->setTerrainElevationProvider(replacement);
    layer->update();
    CHECK(sink->altitude == Catch::Approx(325).margin(.001));
    replacement->onTilesUpdated({});
    layer->update();
    CHECK(sink->altitude == Catch::Approx(125).margin(.001));
    camera->clearTerrainElevationProvider(provider);
    layer->update();
    CHECK_FALSE(sink->draped);
    CHECK(sink->altitude == Catch::Approx(25).margin(.001));
    layer->onRemoved();

    auto reference = provider->getElevationTiles().front();
    object->setPositions({Coord(4326, 10, 10, 25), Coord(4326, 12, 12, 25)});
    const int diagonalUploads = sink->uploads;
    // Inside the route's bounding box, but outside the actual segment.
    reference.tileBounds = RectCoord(Coord(4326, 10, 12, 0), Coord(4326, 10.2, 11.8, 0));
    object->updateTerrain({reference});
    CHECK(sink->uploads == diagonalUploads);
    reference.tileBounds = RectCoord(Coord(4326, 10.9, 11.1, 0), Coord(4326, 11.1, 10.9, 0));
    object->updateTerrain({reference});
    CHECK(sink->uploads == diagonalUploads + 1);

    object->setPositions({Coord(4326, 179, 10, 25), Coord(4326, -179, 10, 25)});
    const int dateLineUploads = sink->uploads;
    object->updateTerrain({reference});
    CHECK(sink->uploads == dateLineUploads);
    reference.tileBounds = RectCoord(Coord(4326, -179.6, 11, 0), Coord(4326, -179.4, 9, 0));
    object->updateTerrain({reference});
    CHECK(sink->uploads == dateLineUploads + 1);

    SECTION("Terrain widths use a complete camera frame during movement") {
        if (DISPLACED_LINE_SUBDIVISION_FACTOR == 0) SKIP("Width draping disabled at compile time");
        struct MovingCamera final : MapCamera3d {
            using MapCamera3d::MapCamera3d;
            bool moveAfterMatrixRead = false;
            std::vector<float> getVpMatrix() override {
                auto matrix = MapCamera3d::getVpMatrix();
                if (moveAfterMatrixRead) {
                    moveAfterMatrixRead = false;
                    // Deterministically publish a second frame between the old
                    // separately locked matrix and origin/scale getter calls.
                    moveToCenterPositionZoom(Coord(4326, 30, 50, 0), 20000000, false);
                }
                return matrix;
            }
        };
        auto movingCamera = std::make_shared<MovingCamera>(map, 62.0f);
        map->setCamera(movingCamera);
        movingCamera->setTerrainElevationProvider(provider);
        movingCamera->moveToCenterPositionZoom(Coord(4326, 11.747, 46.66, 0), 10000000, false);
        layer->onAdded(map, 0);
        layer->clear();
        layer->insert(info, object);
        object->setStyle(style);
        object->setPositions(coordinates);

        const auto checkFrame = [&] {
            const auto state = movingCamera->getRenderState();
            REQUIRE(state);
            LineTerrainView view{{}, state->origin, static_cast<float>(state->viewportSize.y),
                                 static_cast<float>(state->scalingFactor)};
            std::copy(state->viewProjectionMatrix.begin(), state->viewProjectionMatrix.end(), view.vp.begin());
            auto expectedSink = std::make_shared<Sink>();
            Line2dLayerObject expected(map->getCoordinateConverterHelper(), expectedSink, std::make_shared<Shader>(), true);
            expected.setStyle(style);
            expected.updateTerrainView(view);
            expected.setPositions(coordinates, movingCamera->terrainElevationTiles());

            layer->update();
            REQUIRE(sink->vertices.size() == expectedSink->vertices.size());
            for (size_t i = 0; i < sink->vertices.size(); ++i) {
                for (int axis = 0; axis < 3; ++axis)
                    CHECK(sink->vertices[i].position[axis] == expectedSink->vertices[i].position[axis]);
            }
        };
        movingCamera->moveAfterMatrixRead = true;
        checkFrame();
        // The next published camera frame must still refresh terrain geometry.
        movingCamera->moveAfterMatrixRead = false;
        movingCamera->moveToCenterPositionZoom(Coord(4326, 30, 50, 0), 20000000, false);
        checkFrame();
        // Resize the context before the camera publishes its new projection.
        // Both updates must use the height belonging to their camera snapshot.
        map->getRenderingContext()->setViewportSize({1600, 900});
        checkFrame();
        movingCamera->viewportSizeChanged();
        checkFrame();
        layer->onRemoved();
        map->setCamera(camera);
    }

}

TEST_CASE("Elevation revisions ignore unchanged tiles and react to replaced DEM grids") {
    auto converter = CoordinateConversionHelperInterface::independentInstance();
    auto provider = makeCameraElevationProvider(converter, 100);
    const auto reference = provider->getElevationTiles().front();
    const Tiled2dMapTileInfo info(reference.tileBounds, 0, 0, 0, 0, 0);
    auto update = [&](const std::shared_ptr<CpuElevationGrid> &grid, const std::shared_ptr<TextureHolderInterface> &texture, int tessellation = 1) {
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(info, 2), texture, {},
                                            TileState::VISIBLE, tessellation, nullptr, grid));
        provider->onTilesUpdated(tiles);
    };
    auto revision = provider->getRevision();
    update(reference.cpuGrid, reference.texture);
    CHECK(provider->getRevision() == revision);
    auto texture = std::make_shared<CameraTestTextureHolder>();
    update(reference.cpuGrid, texture);
    CHECK(provider->getRevision() == revision);
    CHECK(provider->getElevationTiles().front().texture == texture);
    update(reference.cpuGrid, texture, 3);
    CHECK(provider->getRevision() == revision); // Mesh detail does not change DEM samples.
    auto replaced = std::make_shared<CpuElevationGrid>(*reference.cpuGrid);
    update(replaced, texture);
    CHECK(provider->getRevision() != revision);
    revision = provider->getRevision();
    provider->onTilesUpdated({});
    CHECK(provider->getRevision() != revision);
    revision = provider->getRevision();
    provider->onTilesUpdated({});
    CHECK(provider->getRevision() == revision);
}

struct TestCameraMatrices {
    std::vector<float> viewMatrix;
    std::vector<float> projectionMatrix;
    Vec3D origin{0, 0, 0};
    Vec3D cameraPosition{0, 0, 0};
    float verticalFov = 0;
    float horizontalFov = 0;
    float focusAltitude = 0;
    std::optional<Coord> foregroundGround;
};

static Coord unitSphereCartesianToWgs84SurfaceForTest(const Vec3D &cartesian);

// Builds a top-down orbit camera on the unit-sphere globe, replicating the matrix construction of
// MapCamera3d::computeMatrices (orbit branch) with zero padding, pitch and rotation.
static TestCameraMatrices makeOrbitCamera(double longitude, double latitude, double cameraDistance, double fovyDeg, double aspect,
                                          double cameraPitch = 0.0, double angle = 0.0) {
    TestCameraMatrices cam;
    cam.viewMatrix.assign(16, 0.0f);
    cam.projectionMatrix.assign(16, 0.0f);

    Matrix::perspectiveM(cam.projectionMatrix, 0, (float)fovyDeg, (float)aspect, (float)(cameraDistance - 1.0),
                         (float)(cameraDistance + 1.0));

    const double lo = (longitude - 180.0) * M_PI / 180.0;
    const double la = (latitude - 90.0) * M_PI / 180.0;
    const double x = std::sin(la) * std::cos(lo);
    const double y = std::cos(la);
    const double z = -(std::sin(la) * std::sin(lo));

    Matrix::setIdentityM(cam.viewMatrix, 0);
    Matrix::translateM(cam.viewMatrix, 0, 0.0f, 0.0f, (float)-cameraDistance);
    Matrix::rotateM(cam.viewMatrix, 0, (float)-cameraPitch, 1.0f, 0.0f, 0.0f);
    Matrix::rotateM(cam.viewMatrix, 0, (float)-angle, 0.0f, 0.0f, 1.0f);
    Matrix::translateM(cam.viewMatrix, 0, 0.0f, 0.0f, -1.0f); // -1 - focusPointAltitude/R (alt 0)
    Matrix::rotateM(cam.viewMatrix, 0, (float)latitude, 1.0f, 0.0f, 0.0f);
    Matrix::rotateM(cam.viewMatrix, 0, (float)-longitude, 0.0f, 1.0f, 0.0f);
    Matrix::rotateM(cam.viewMatrix, 0, -90.0f, 0.0f, 1.0f, 0.0f);
    Matrix::translateM(cam.viewMatrix, 0, (float)x, (float)y, (float)z);

    cam.origin = Vec3D(x, y, z);

    std::vector<float> inverseView(16, 0.0f);
    Matrix::invertM(inverseView, 0, cam.viewMatrix, 0);
    Vec4D cameraH = Matrix::multiply(inverseView, Vec4D(0.0, 0.0, 0.0, 1.0));
    cam.cameraPosition = Vec3D(cameraH.x / cameraH.w, cameraH.y / cameraH.w, cameraH.z / cameraH.w);

    cam.verticalFov = (float)fovyDeg;
    cam.horizontalFov = (float)(fovyDeg * aspect);
    return cam;
}

class CameraTestSnapshotListener final : public MapCameraListenerInterface {
  public:
    TestCameraMatrices snapshot;

    void onVisibleBoundsChanged(const RectCoord &, double) override {}
    void onRotationChanged(float) override {}
    void onMapInteraction() override {}
    void onCameraChange(const std::vector<float> &view, const std::vector<float> &projection, const Vec3D &origin,
                        float verticalFov, float horizontalFov, float, float, float focusAltitude, const Coord &, float) override {
        snapshot.viewMatrix = view;
        snapshot.projectionMatrix = projection;
        snapshot.origin = origin;
        snapshot.verticalFov = verticalFov;
        snapshot.horizontalFov = horizontalFov;
        snapshot.focusAltitude = focusAltitude;
    }
};

static TestCameraMatrices makeProductionOrbitCamera(const Coord &focus, double zoom, float pitch, float bearing,
                                                    float displacement = -0.01f,
                                                    std::optional<double> terrainHeight = std::nullopt,
                                                    int viewportWidth = 1179, int viewportHeight = 2556,
                                                    bool captureForeground = false, float ppi = 62.0f) {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    renderingContext->setViewportSize({viewportWidth, viewportHeight});
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, ppi, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    if (terrainHeight) {
        camera->setDepthRenderingRequired(camera.get(), true);
        camera->setTerrainElevationProvider(makeCameraElevationProvider(map->getCoordinateConverterHelper(), terrainHeight));
    }
    auto listener = std::make_shared<CameraTestSnapshotListener>();
    camera->addListener(listener);
    camera->setPitchLimits(0.0f, 90.0f);
    camera->setCameraConfig(Camera3dConfig("orbit_test", false, std::nullopt, 0, 200000000.0f, 1000.0f,
                                           CameraInterpolation({{0.0f, pitch}, {1.0f, pitch}}),
                                           CameraInterpolation({{0.0f, displacement}, {1.0f, displacement}})),
                            std::nullopt, std::nullopt, std::nullopt);
    camera->moveToCenterPositionZoom(focus, zoom, false);
    camera->setRotation(bearing, false);
    camera->updateMatrices();
    camera->notifyListenerBoundsChange();
    listener->snapshot.cameraPosition = camera->getLastCameraPosition().value();
    if (captureForeground) {
        const auto foreground = camera->coordFromScreenPosition(
            Vec2F(viewportWidth * 0.5f, viewportHeight * 0.75f));
        if (foreground.systemIdentifier != -1) listener->snapshot.foregroundGround = foreground;
    }
    return listener->snapshot;
}

static Coord unitSphereCartesianToWgs84SurfaceForTest(const Vec3D &cartesian) {
    const auto up = Vec3DHelper::normalize(cartesian);
    double longitude = std::atan2(up.x, up.z) * 180.0 / M_PI - 90.0;
    if (longitude < -180.0)
        longitude += 360.0;
    if (longitude > 180.0)
        longitude -= 360.0;
    const double latitude = std::asin(std::clamp(up.y, -1.0, 1.0)) * 180.0 / M_PI;
    return Coord(CoordinateSystemIdentifiers::EPSG4326(), longitude, latitude, 0.0);
}

class RasterScaleTestSource final : public Tiled2dMapRasterSource {
  public:
    RasterScaleTestSource(const MapCoordinateSystem &system, const std::shared_ptr<Tiled2dMapLayerConfig> &config, float ppi)
        : Tiled2dMapRasterSource(MapConfig(system), config, std::make_shared<CoordinateConversionHelper>(system, false),
                                 std::make_shared<TestScheduler>(), {}, {}, ppi, "raster") {}

    void updateOrbit(const Coord &focus, double zoom, float pitch, int width, int height = 1000, float displacement = 0, float bearing = 0) {
        const auto cam = makeProductionOrbitCamera(focus, zoom, pitch, bearing, displacement, std::nullopt, width, height, false, screenDensityPpi);
        lastCamera = cam;
        lastViewport = Vec2D(width, height);
        onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                       width, height, cam.focusAltitude, focus, zoom, cam.cameraPosition, MapCamera3dMode::ORBIT);
    }

    // Longer screen edge, in pixels, of one texel of a square `textureSize` texture on `tile` around `point`,
    // measured over a quarter tile in each layer axis with the last orbit camera.
    double screenTexelLengthAt(const Tiled2dMapTileInfo &tile, const Coord &point, int textureSize) {
        constexpr double sample = 0.25;
        const double dx = (tile.bounds.bottomRight.x - tile.bounds.topLeft.x) * sample;
        const double dy = (tile.bounds.bottomRight.y - tile.bounds.topLeft.y) * sample;
        const auto screenPx = [&](double x, double y) {
            const auto view = transformToView(Coord(tile.bounds.topLeft.systemIdentifier, x, y, 0), lastCamera.viewMatrix,
                                              lastCamera.origin);
            const auto ndc = projectToScreen(view, lastCamera.projectionMatrix);
            return Vec2D(ndc.x * lastViewport.x / 2.0, ndc.y * lastViewport.y / 2.0);
        };
        const double eastWest = Vec2DHelper::distance(screenPx(point.x - dx / 2, point.y), screenPx(point.x + dx / 2, point.y));
        const double northSouth = Vec2DHelper::distance(screenPx(point.x, point.y - dy / 2), screenPx(point.x, point.y + dy / 2));
        return std::max(eastWest, northSouth) / (sample * textureSize);
    }

    void updateFlat(const Coord &point, double zoom) {
        const RectCoord bounds(Coord(3857, point.x - 500, point.y + 500, 0), Coord(3857, point.x + 500, point.y - 500, 0));
        onVisibleBoundsChanged(bounds, 0, zoom);
    }

    void onVisibleTilesChanged(const std::vector<VisibleTilesLayer> &pyramid, bool, int) override {
        currentPyramid = pyramid;
    }

    std::optional<Tiled2dMapTileInfo> tileAt(const Coord &point, int offset = 0) const {
        std::optional<Tiled2dMapTileInfo> selected;
        for (const auto &layer : currentPyramid) {
            if (layer.targetZoomLevelOffset != offset) continue;
            for (const auto &tile : layer.visibleTiles) {
                const auto &info = tile.tileInfo;
                if ((!selected || selected->zoomIdentifier < info.zoomIdentifier) &&
                    coordsutil::checkRectContainsCoord(info.bounds, point)) {
                    selected = info;
                }
            }
        }
        return selected;
    }

    int levelAt(const Coord &point, int offset = 0) const {
        const auto tile = tileAt(point, offset);
        return tile ? tile->zoomIdentifier : -1;
    }

  private:
    TestCameraMatrices lastCamera;
    Vec2D lastViewport = Vec2D(0, 0);
};

TEST_CASE("Ridian hillshade selects z10 and z11 on the flat map and one level less on the globe at zoom 10 and 220 PPI",
          "[globe-raster-scale]") {
    const auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "hillshade", "", std::nullopt, Tiled2dMapZoomInfo(1, 1, 0, true, false, true, true),
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 13));
    config->rasterTileSize = 512;
    const Coord focus(4326, 8.14, 46.62, 0);
    const auto point = CoordinateConversionHelperInterface::independentInstance()->convert(3857, focus);
    const double zoom = 500000000.0 / 1024;
    RasterScaleTestSource flat(CoordinateSystemFactory::getEpsg3857System(), config, 220);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, 220);
    flat.updateFlat(point, zoom);
    globe.updateOrbit(focus, zoom, 0, 1600);
    CHECK(flat.levelAt(point, -1) == 10);
    CHECK(flat.levelAt(point, 0) == 11);
    // On the globe a Mercator tile at 46.6 degrees covers cos(46.6) = 0.69 of its flat size, so the
    // same texel density needs less detail than on the flat Mercator map.
    CHECK(globe.levelAt(point, -1) == 9);
    CHECK(globe.levelAt(point, 0) == 10);
}

TEST_CASE("Face-on globe raster tiles switch at the flat map's camera zoom times cos(latitude)", "[globe-raster-scale]") {
    const auto width = GENERATE(640, 1600);
    const double latitude = GENERATE(0.1, 60.1);
    const bool adaptToScreen = GENERATE(false, true);
    const bool skipLevel = GENERATE(false, true);
    const float ppi = 62;
    const float scaleFactor = 1.25f;
    auto levels = Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 13);
    if (skipLevel) levels.erase(std::find(levels.begin(), levels.end(), 10));
    const auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "raster", "", std::nullopt, Tiled2dMapZoomInfo(scaleFactor, 0, 0, adaptToScreen, false, true, true), levels);
    config->rasterTileSize = 512;
    const Coord focus(4326, 8.14, latitude, 0);
    const auto point = CoordinateConversionHelperInterface::independentInstance()->convert(3857, focus);
    RasterScaleTestSource flat(CoordinateSystemFactory::getEpsg3857System(), config, ppi);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, ppi);
    const double switchZoom = config->getZoomFactorAtIdentifier(11) * (adaptToScreen ? ppi * 0.00028 / 0.0254 : 1.0);
    // Globe tiles cover cos(latitude) of their flat Mercator size, so the same texel density
    // needs a camera that is closer by that factor.
    const double globeSwitchZoom = switchZoom * std::cos(latitude * M_PI / 180.0);
    CAPTURE(width, latitude, adaptToScreen, skipLevel);
    for (const double relativeScale : {1.03, 1.0, 0.97}) {
        // With density adaptation the switch may lie between two representable camera floats.
        const float zoom = static_cast<float>(switchZoom * relativeScale);
        flat.updateFlat(point, zoom);
        globe.updateOrbit(focus, static_cast<float>(globeSwitchZoom * relativeScale), 0, width);
        if (relativeScale != 1.0 || !adaptToScreen) {
            REQUIRE(flat.levelAt(point) == (relativeScale > 1.0 ? (skipLevel ? 9 : 10) : 11));
        }
        if (relativeScale != 1.0) {
            CHECK(globe.levelAt(point) == flat.levelAt(point));
        }
    }
    globe.updateOrbit(focus, globeSwitchZoom * 0.97, 60, width);
    CHECK(globe.levelAt(point) == (skipLevel ? 9 : 10));
}

TEST_CASE("Mercator globe raster selection coarsens both polar caps and still refines on zoom-in", "[globe-raster-scale]") {
    const double latitude = GENERATE(84.8, -84.8);
    const Coord focus(4326, 8.14, latitude, 0);
    const auto point = CoordinateConversionHelperInterface::independentInstance()->convert(3857, focus);
    const auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "polar-raster", "", std::nullopt, Tiled2dMapZoomInfo(1, 1, 0, true, false, true, true),
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 13));
    RasterScaleTestSource flat(CoordinateSystemFactory::getEpsg3857System(), config, 430);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, 430);

    double zoom = 46000000;
    flat.updateFlat(point, zoom);
    globe.updateOrbit(focus, zoom, 24, 1878);
    const int overviewLevel = globe.levelAt(point);
    REQUIRE(overviewLevel >= 1);
    CHECK(overviewLevel < flat.levelAt(point));
    CHECK(globe.levelAt(point, -1) == overviewLevel - 1);

    zoom /= 4;
    flat.updateFlat(point, zoom);
    globe.updateOrbit(focus, zoom, 24, 1878);
    CHECK(globe.levelAt(point) > overviewLevel);
    CHECK(globe.levelAt(point) <= flat.levelAt(point) - 2);
}

TEST_CASE("Polar parent coarsening respects the weakest projected direction across the tile", "[globe-raster-scale]") {
    const auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "polar-raster", "", std::nullopt, Tiled2dMapZoomInfo(1, 1, 0, true, false, true, true),
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 13));
    config->rasterTileSize = 512;
    config->setForceDrawPreviousLayers(true);
    config->setCrossfadeDrawPreviousLayers(true);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, 430);
    // Survey camera O027. Check points inside the tiles, away from their boundaries.
    globe.updateOrbit(Coord(4326, 0, 80, 0), 46'000'000, 24.3872f, 1878, 2670, 0.292646f, 32);
    const auto atZ4 = [](double x, double y) {
        constexpr double halfWorld = 20037508.34;
        return Coord(3857, (x / 8.0 - 1.0) * halfWorld, (1.0 - y / 8.0) * halfWorld, 0);
    };
    CHECK(globe.levelAt(atZ4(4.25, 3.25)) == 4);
    CHECK(globe.levelAt(atZ4(7.25, 4.25)) == 5);

    // Zoom through the new parent/child boundary. The z5 overlay must start
    // transparent even when the old calibrated threshold would already have split.
    TestTiled2dMapRasterSource readyTiles(config);
    std::optional<float> previousAlpha;
    for (int zoom = 30'000'000; zoom >= 14'000'000; zoom -= 50'000) {
        globe.updateOrbit(Coord(4326, 0, 80, 0), zoom, 24.3872f, 1878, 2670, 0.292646f, 32);
        const auto child = globe.tileAt(atZ4(4.25, 3.25));
        if (!child || child->zoomIdentifier != 5) continue;
        const auto parent = globe.tileAt(atZ4(4.25, 3.25), -1);
        REQUIRE(parent);
        REQUIRE(parent->zoomIdentifier == 4);
        readyTiles.seedCrossfadeTiles(*parent, *child, child->precisionMetric);
        readyTiles.updateZoomLevelFadesForTest();
        const float alpha = readyTiles.fadeInfos().at(*child).overlayTargetAlpha;
        CAPTURE(zoom, alpha, previousAlpha);
        if (previousAlpha) {
            REQUIRE(alpha >= *previousAlpha);
            CHECK(alpha - *previousAlpha < 0.02f);
        } else {
            CHECK(alpha < 0.02f);
        }
        previousAlpha = alpha;
    }
    REQUIRE(previousAlpha);
    CHECK(*previousAlpha > 0.5f);
}

TEST_CASE("Directional raster split applies the zoom level scale factor without its tile size part", "[globe-raster-scale]") {
    // 256 px style source: factor 2 comes entirely from the tile size.
    CHECK(rasterDirectionalDetailScale(2.0, 2.0) == 1.0);
    // Layer-wide override 1.5 on a 256 px source keeps the override.
    CHECK(rasterDirectionalDetailScale(3.0, 2.0) == Catch::Approx(1.5));
    // An explicit source factor contains no tile size part, whatever the tile size.
    CHECK(rasterDirectionalDetailScale(4.0, 1.0) == 4.0);
    CHECK(rasterDirectionalDetailScale(1.0, 1.0) == 1.0);
    // 1024 px source with override 2: the tile size part (0.5) is removed, not the override.
    CHECK(rasterDirectionalDetailScale(1.0, 0.5) == 2.0);
    // A factor below 1 lowers the detail, including the implicit 3D default.
    CHECK(rasterDirectionalDetailScale(0.5, 1.0) == 0.5);
    CHECK(rasterDirectionalDetailScale(0.75, 1.0) == 0.75);
    // Robust against a missing scale or factor.
    CHECK(rasterDirectionalDetailScale(3.0, 0.0) == 3.0);
    CHECK(rasterDirectionalDetailScale(0.0, 1.0) == 1.0);
}

TEST_CASE("Polar raster child crossfades continuously between refinement thresholds", "[globe-raster-scale][crossfade]") {
    const double latitude = GENERATE(84.8, -84.8);
    const Coord focus(4326, 8.14, latitude, 0);
    const auto point = CoordinateConversionHelperInterface::independentInstance()->convert(3857, focus);
    const auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "polar-crossfade", "", std::nullopt, Tiled2dMapZoomInfo(1, 1, 0, true, false, true, true),
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 13));
    config->rasterTileSize = GENERATE(0, 512);
    config->setForceDrawPreviousLayers(true);
    config->setCrossfadeDrawPreviousLayers(true);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, 430);
    TestTiled2dMapRasterSource readyTiles(config);

    // Follow the same z6 tile from its parent's split to its own split. Its poleward row
    // has a different Mercator scale from the parent and previously reset its alpha near 9.88M.
    std::optional<float> previousAlpha;
    for (int zoom = 13'000'000; zoom >= 2'000'000; zoom -= 25'000) {
        globe.updateOrbit(focus, zoom, 0, 1878);
        const auto child = globe.tileAt(point);
        REQUIRE(child);
        if (child->zoomIdentifier != 6) continue;
        const auto parent = globe.tileAt(point, -1);
        REQUIRE(parent);
        REQUIRE(parent->zoomIdentifier == 5);
        readyTiles.seedCrossfadeTiles(*parent, *child, child->precisionMetric);
        readyTiles.updateZoomLevelFadesForTest();
        const float alpha = readyTiles.fadeInfos().at(*child).overlayTargetAlpha;
        CAPTURE(latitude, zoom, alpha, previousAlpha);
        if (previousAlpha) {
            REQUIRE(alpha >= *previousAlpha);
            CHECK(alpha - *previousAlpha < 0.02f);
        } else {
            CHECK(alpha < 0.02f);
        }
        previousAlpha = alpha;
    }
    REQUIRE(previousAlpha);
    CHECK(*previousAlpha > 0.98f);
}

TEST_CASE("Geographic globe raster tiles switch at the equator's camera zoom times max(cos(latitude), 0.5)",
          "[globe-raster-scale]") {
    const double latitude = GENERATE(0.1, 45.1, -45.1, 75.1, 88.0);
    const bool adaptToScreen = GENERATE(false, true);
    const int rasterTileSize = GENERATE(0, 512);
    const float ppi = 220;
    const auto config = std::make_shared<Epsg4326Tiled2dMapLayerConfig>(
        "geographic-raster", "", std::nullopt, Tiled2dMapZoomInfo(1, 0, 0, adaptToScreen, false, true, true),
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 13));
    config->rasterTileSize = rasterTileSize;
    const Coord focus(4326, 8.14, latitude, 0);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, ppi);
    const double switchZoom = config->getZoomFactorAtIdentifier(11) * (adaptToScreen ? ppi * 0.00028 / 0.0254 : 1.0);
    // A 2:1 geographic tile is calibrated to its width at the equator. Poleward its width shrinks with
    // cos(latitude) until its constant height is the coarser texel direction, from 60 degrees on.
    const double globeSwitchZoom = switchZoom * std::max(std::cos(latitude * M_PI / 180.0), 0.5);
    CAPTURE(latitude, adaptToScreen, rasterTileSize);
    for (const double relativeScale : {1.03, 0.97}) {
        globe.updateOrbit(focus, globeSwitchZoom * relativeScale, 0, 1600);
        CHECK(globe.levelAt(focus) == (relativeScale > 1.0 ? 10 : 11));
    }
}

TEST_CASE("Geographic globe raster keeps the coarser screen texel within the equator's band at every latitude",
          "[globe-raster-scale]") {
    constexpr int textureSize = 512;
    const auto config = std::make_shared<Epsg4326Tiled2dMapLayerConfig>(
        "geographic-raster", "", std::nullopt, Tiled2dMapZoomInfo(1, 0, 0, true, false, true, true),
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 16));
    config->rasterTileSize = GENERATE(0, 512);
    RasterScaleTestSource globe(CoordinateSystemFactory::getUnitSphereSystem(), config, 220);

    // Sweep the camera over two octaves and measure the longer screen edge of a texel of the selected tile.
    const auto texelBand = [&](double latitude) {
        const Coord focus(4326, 8.14, latitude, 0);
        double shortest = std::numeric_limits<double>::infinity();
        double longest = 0.0;
        for (double zoom = 400'000; zoom >= 100'000; zoom *= 0.98) {
            globe.updateOrbit(focus, zoom, 0, 1600);
            const auto tile = globe.tileAt(focus);
            REQUIRE(tile);
            const double texel = globe.screenTexelLengthAt(*tile, focus, textureSize);
            shortest = std::min(shortest, texel);
            longest = std::max(longest, texel);
        }
        return std::make_pair(shortest, longest);
    };
    const auto [equatorShortest, equatorLongest] = texelBand(0.1);
    // One level per octave: the selected texel spans a factor of two at any latitude.
    CHECK(equatorLongest / equatorShortest == Catch::Approx(2.0).epsilon(0.05));
    for (const double latitude : {30.1, 60.1, 75.1, -82.1}) {
        const auto [shortest, longest] = texelBand(latitude);
        CAPTURE(latitude, equatorShortest, equatorLongest, shortest, longest);
        CHECK(shortest == Catch::Approx(equatorShortest).epsilon(0.05));
        CHECK(longest == Catch::Approx(equatorLongest).epsilon(0.05));
    }
}

// Captures the selected tile pyramid without forwarding to the real load scheduling, so the selection
// logic (onCameraChange) can be tested in isolation without the full actor/loader setup.
class GlobeTestSource : public TestTiled2dMapVectorSource {
  public:
    using TestTiled2dMapVectorSource::TestTiled2dMapVectorSource;
    bool scheduleCapturedTiles = false;

    void onVisibleTilesChanged(const std::vector<VisibleTilesLayer> &pyramid, bool keepMultipleLevels,
                               int keepZoomLevelOffset = 0) override {
        capturedLayers = pyramid;
        currentPyramid = pyramid;
        if (scheduleCapturedTiles) {
            TestTiled2dMapVectorSource::onVisibleTilesChanged(pyramid, keepMultipleLevels, keepZoomLevelOffset);
        }
    }
};

class TerrainGlobeTestSource : public GlobeTestSource {
  public:
    TerrainGlobeTestSource(MapConfig mapConfig, std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper,
                           std::shared_ptr<Tiled2dMapLayerConfig> layerConfig, std::shared_ptr<TestScheduler> scheduler,
                           std::vector<std::shared_ptr<LoaderInterface>> loaders)
        : GlobeTestSource(mapConfig, conversionHelper, layerConfig, scheduler, loaders) {
        setDisplacedTerrainTileSelectionEnabled(true);
    }

    // exposes shouldRetainLoadedTileUntilReplacementReady(), which folds together
    // shouldKeepSeedLevelIn3dPyramid()/get3dCullingElevationOffsetMin()/Max() -- so a
    // regression in what setDisplacedTerrainTileSelectionEnabled(true) configures is caught.
    bool retainsLoadedTileUntilReplacementReady() const { return shouldRetainLoadedTileUntilReplacementReady(); }
    int surroundRefinement() const { return poseSurroundRefinement; }
    size_t poseCacheBytesHeld() const { return poseTileCacheBytes; }
    size_t poseCacheTiles() const { return poseTileCache.size(); }
};

static std::shared_ptr<GlobeTestSource> makeGlobeSource(std::shared_ptr<TestScheduler> scheduler,
                                                        std::vector<std::shared_ptr<LoaderInterface>> loaders) {
    auto mapConfig = MapConfig(CoordinateSystemFactory::getUnitSphereSystem());
    auto conversionHelper = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    // A shallow level range keeps the refinement walk bounded for the synthetic test cameras (which pair a
    // fixed zoom with varying distances); the selection logic under test is the same at any depth.
    return std::make_shared<GlobeTestSource>(mapConfig, conversionHelper, createTestLayerConfig(/*maxZoomLevel*/ 6), scheduler,
                                             loaders);
}

static std::shared_ptr<TerrainGlobeTestSource> makeTerrainGlobeSource(std::shared_ptr<TestScheduler> scheduler,
                                                                      std::vector<std::shared_ptr<LoaderInterface>> loaders,
                                                                      bool maskTile = false, int maxZoomLevel = 6,
                                                                      int minZoomLevel = 0) {
    auto mapConfig = MapConfig(CoordinateSystemFactory::getUnitSphereSystem());
    auto conversionHelper = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.maskTile = maskTile;
    auto config =
        std::make_shared<Epsg3857Tiled2dMapLayerConfig>("mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
                                                        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(minZoomLevel, maxZoomLevel));
    return std::make_shared<TerrainGlobeTestSource>(mapConfig, conversionHelper, config, scheduler, loaders);
}

} // namespace

TEST_CASE("Tiled2dMapSource displaced terrain tile selection configures conservative retention") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto source = makeTerrainGlobeSource(scheduler, loaders);

    // setDisplacedTerrainTileSelectionEnabled(true) (see TerrainGlobeTestSource's constructor)
    // must leave the source in the same conservative-retention configuration
    // Tiled2dMapRasterSource itself already relies on -- a regression here would silently
    // change tile retention for a shipping feature (Tiled2dMapRasterLayer).
    CHECK(source->retainsLoadedTileUntilReplacementReady());
}

TEST_CASE("Tiled2dMapSource retains fine terrain until a coarser replacement is ready") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        createTestLayerConfig(), scheduler, std::vector<std::shared_ptr<LoaderInterface>>{});
    source->enableDisplacedTerrainTileSelectionForTest();

    const auto fineTile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 0, 0), Coord(3857, 1, 1, 0)), 0, 0, 0, 2, 2);
    const auto coarseTile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 0, 0), Coord(3857, 2, 2, 0)), 0, 0, 0, 1, 1);
    source->seedTileForTest(fineTile, true);

    VisibleTilesLayer coarserSelection(0, 0);
    coarserSelection.visibleTiles.insert(PrioritizedTiled2dMapTileInfo(coarseTile, 0));
    source->onVisibleTilesChangedForTest({coarserSelection}, true);
    CHECK(source->getCurrentTiles().count(fineTile) == 1);

    source->seedTileForTest(coarseTile, false);
    source->setTileReady(Tiled2dMapVersionedTileInfo(coarseTile, 0));
    CHECK(source->getCurrentTiles().count(fineTile) == 0);
}

TEST_CASE("Tiled2dMapSource gives terrain tiles a setup mask before they are ready") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.maskTile = true;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 2));
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, std::make_shared<TestScheduler>(), std::vector<std::shared_ptr<LoaderInterface>>{});

    const auto tile = Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 0, 0), Coord(3857, 1, 1, 0)), 0, 0, 0, 2, 2);
    source->seedTileForTest(tile, false);
    source->updateTileMasksForTest();

    CHECK(source->getCurrentTileStates().at(tile) == TileState::IN_SETUP);
    CHECK(source->tileMaskCountForTest(tile) == 1);
}

TEST_CASE("Tiled2dMapSource orbit camera selects tiles") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto source = makeGlobeSource(scheduler, loaders);

    const auto cam = makeOrbitCamera(/*longitude*/ 8.0, /*latitude*/ 47.0, /*cameraDistance*/ 1.2, /*fovyDeg*/ 42.0,
                                     /*aspect*/ 1.0);

    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           /*width*/ 1000.0f, /*height*/ 1000.0f, /*focusPointAltitude*/ 0.0f,
                           Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), /*zoom*/ 100000.0, cam.cameraPosition,
                           MapCamera3dMode::ORBIT);

    // The orbit camera looking at the globe must select a non-empty set of terrain tiles.
    CHECK(source->capturedTileCount() > 0);
}

TEST_CASE("Tiled2dMapSource default 3d selection exports crossfade precision metrics") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};

    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.numDrawPreviousLayers = 1;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 6));
    layerConfig->setForceDrawPreviousLayers(true);
    layerConfig->setCrossfadeDrawPreviousLayers(true);

    auto mapConfig = MapConfig(CoordinateSystemFactory::getUnitSphereSystem());
    auto conversionHelper = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    auto source = std::make_shared<GlobeTestSource>(mapConfig, conversionHelper, layerConfig, scheduler, loaders);

    const auto cam = makeOrbitCamera(/*longitude*/ 8.0, /*latitude*/ 47.0, /*cameraDistance*/ 1.2, /*fovyDeg*/ 42.0,
                                     /*aspect*/ 1.0);
    const auto focus = Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           /*width*/ 1000.0f, /*height*/ 1000.0f, /*focusPointAltitude*/ 0.0f, focus, /*zoom*/ 100000.0,
                           cam.cameraPosition, MapCamera3dMode::ORBIT);

    REQUIRE(source->capturedLayers.size() >= 2);
    REQUIRE(!source->capturedLayers[0].visibleTiles.empty());
    REQUIRE(!source->capturedLayers[1].visibleTiles.empty());

    auto containsTile = [](const RectCoord &parent, const RectCoord &child) {
        const double parentMinX = std::min(parent.topLeft.x, parent.bottomRight.x);
        const double parentMaxX = std::max(parent.topLeft.x, parent.bottomRight.x);
        const double parentMinY = std::min(parent.topLeft.y, parent.bottomRight.y);
        const double parentMaxY = std::max(parent.topLeft.y, parent.bottomRight.y);
        const double childMinX = std::min(child.topLeft.x, child.bottomRight.x);
        const double childMaxX = std::max(child.topLeft.x, child.bottomRight.x);
        const double childMinY = std::min(child.topLeft.y, child.bottomRight.y);
        const double childMaxY = std::max(child.topLeft.y, child.bottomRight.y);
        return parentMinX <= childMinX && parentMaxX >= childMaxX && parentMinY <= childMinY && parentMaxY >= childMaxY;
    };

    bool foundMatchingParent = false;
    for (const auto &currentTile : source->capturedLayers[0].visibleTiles) {
        REQUIRE(currentTile.tileInfo.precisionMetric < 1.0);
        REQUIRE(currentTile.tileInfo.precisionMetric > 0.0);
        for (const auto &parentTile : source->capturedLayers[1].visibleTiles) {
            if (parentTile.tileInfo.zoomIdentifier < currentTile.tileInfo.zoomIdentifier &&
                containsTile(parentTile.tileInfo.bounds, currentTile.tileInfo.bounds) &&
                parentTile.tileInfo.precisionMetric == Catch::Approx(currentTile.tileInfo.precisionMetric)) {
                foundMatchingParent = true;
                break;
            }
        }
        if (foundMatchingParent) {
            break;
        }
    }
    REQUIRE(foundMatchingParent);
}

TEST_CASE("Finest-level globe tiles finish their crossfade one level past the parent split", "[crossfade]") {
    struct Metric : GlobeTestSource {
        using GlobeTestSource::precisionMetricForZoomInterval;
    };
    const auto levels = createTestLayerConfig(4)->getZoomLevelInfos();
    const auto &previous = levels[3];
    const auto &finest = levels[4];
    constexpr double parentSplit = 1000.0;

    // Levels with a split of their own fade until it.
    CHECK(childFadeEndZoom(parentSplit, 600.0, false, previous.zoom, finest.zoom) == 600.0);

    // The finest level ends its fade one level range after the parent split, so one level past it the
    // tiles are fully opaque instead of approaching 1 only towards zoom 0.
    const double end = childFadeEndZoom(parentSplit, 0.0, true, previous.zoom, finest.zoom);
    CHECK(end == Catch::Approx(parentSplit * finest.zoom / previous.zoom));
    CHECK(Metric::precisionMetricForZoomInterval(previous, finest, parentSplit, end, end) == Catch::Approx(1.0));
    CHECK(Metric::precisionMetricForZoomInterval(previous, finest, parentSplit, 0.0, end) < 0.9);
}

TEST_CASE("Tiled2dMapSource orbit camera skips recompute for unchanged input") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto source = makeGlobeSource(scheduler, loaders);

    const auto cam = makeOrbitCamera(8.0, 47.0, 1.2, 42.0, 1.0);
    const auto focus = Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0);

    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f, 1000.0f,
                           0.0f, focus, 100000.0, cam.cameraPosition, MapCamera3dMode::ORBIT);
    const size_t firstCount = source->capturedTileCount();
    REQUIRE(firstCount > 0);

    // Same inputs again: the selection is unchanged, so the walk is skipped but the previously captured
    // selection must remain valid (non-empty).
    source->capturedLayers.clear();
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f, 1000.0f,
                           0.0f, focus, 100000.0, cam.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(source->capturedLayers.empty()); // early-out: no re-emit

    // A moved camera recomputes and selects tiles again.
    const auto cam2 = makeOrbitCamera(9.5, 46.0, 1.2, 42.0, 1.0);
    source->onCameraChange(cam2.viewMatrix, cam2.projectionMatrix, cam2.origin, cam2.verticalFov, cam2.horizontalFov, 1000.0f,
                           1000.0f, 0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), 9.5, 46.0, 0.0), 100000.0,
                           cam2.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(source->capturedTileCount() > 0);
}

TEST_CASE("Tiled2dMapSource orbit camera refines both sides of the antimeridian") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};

    auto selectTiles = [&](double longitude) {
        auto source = makeTerrainGlobeSource(scheduler, loaders);
        const auto cam = makeOrbitCamera(longitude, /*latitude*/ 0.0, /*cameraDistance*/ 1.05, /*fovyDeg*/ 42.0,
                                         /*aspect*/ 1.0);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f,
                               1000.0f, 0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), longitude, 0.0, 0.0), 100000.0,
                               cam.cameraPosition, MapCamera3dMode::ORBIT);
        return source;
    };

    auto maxSelectedLevel = [](const std::shared_ptr<GlobeTestSource> &source) {
        int maxLevel = -1;
        for (const auto &layer : source->capturedLayers) {
            for (const auto &tile : layer.visibleTiles) {
                maxLevel = std::max(maxLevel, tile.tileInfo.zoomIdentifier);
            }
        }
        return maxLevel;
    };

    // The same equatorial view away from the seam defines the expected detail level.
    const auto reference = selectTiles(0.0);
    const int referenceMaxLevel = maxSelectedLevel(reference);
    REQUIRE(referenceMaxLevel > 0);

    // Just east of the antimeridian, the ground across the seam is equally close and must not lose detail.
    const auto seam = selectTiles(179.5);
    const int seamMaxLevel = maxSelectedLevel(seam);
    CHECK(seamMaxLevel == referenceMaxLevel);

    const int numTilesX = 1 << seamMaxLevel;
    bool eastOfSeamAtMaxLevel = false; // last column, longitude just below +180
    bool westOfSeamAtMaxLevel = false; // first column, longitude just above -180
    for (const auto &layer : seam->capturedLayers) {
        for (const auto &tile : layer.visibleTiles) {
            if (tile.tileInfo.zoomIdentifier != seamMaxLevel) {
                continue;
            }
            eastOfSeamAtMaxLevel = eastOfSeamAtMaxLevel || tile.tileInfo.x == numTilesX - 1;
            westOfSeamAtMaxLevel = westOfSeamAtMaxLevel || tile.tileInfo.x == 0;
        }
    }
    CHECK(eastOfSeamAtMaxLevel);
    CHECK(westOfSeamAtMaxLevel);
}

TEST_CASE("Tiled2dMapSource orbit camera near the pole selects coarser levels than at the equator") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};

    // The level under the focus: a view from this distance spans many latitudes, and terrain orbits
    // size each tile from its own ground footprint, so the view's maximum comes from its lowest latitude.
    auto maxSelectedLevelAt = [&](double latitude) {
        auto source = makeTerrainGlobeSource(scheduler, loaders);
        const auto cam = makeOrbitCamera(/*longitude*/ 8.0, latitude, /*cameraDistance*/ 1.05, /*fovyDeg*/ 42.0,
                                         /*aspect*/ 1.0);
        const Coord focus(CoordinateSystemIdentifiers::EPSG4326(), 8.0, latitude, 0.0);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f,
                               1000.0f, 0.0f, focus, 100000.0, cam.cameraPosition, MapCamera3dMode::ORBIT);
        const auto focus3857 = CoordinateConversionHelperInterface::independentInstance()->convert(3857, focus);
        int maxLevel = -1;
        for (const auto &layer : source->capturedLayers) {
            if (layer.targetZoomLevelOffset != 0) continue;
            for (const auto &tile : layer.visibleTiles) {
                if (coordsutil::checkRectContainsCoord(tile.tileInfo.bounds, focus3857)) {
                    maxLevel = std::max(maxLevel, tile.tileInfo.zoomIdentifier);
                }
            }
        }
        return maxLevel;
    };

    const int equatorMaxLevel = maxSelectedLevelAt(0.0);
    REQUIRE(equatorMaxLevel > 0);

    // At latitude 80 a mercator tile covers cos(80°) ~ 1/6 of the ground it covers at the equator, so the
    // same ground resolution is reached ~2.5 levels earlier; without that correction polar tiles oversample.
    const int polarMaxLevel = maxSelectedLevelAt(80.0);
    CHECK(polarMaxLevel < equatorMaxLevel);
    CHECK(polarMaxLevel <= equatorMaxLevel - 2);
}

TEST_CASE("Tiled2dMapSource tilted orbit camera selects tiles") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};

    // A tilted, closer orbit camera (as used for the 3D terrain view) must still select tiles.
    for (double pitch : {20.0, 40.0, 60.0}) {
        for (double distance : {1.05, 1.2, 2.0}) {
            const auto cam = makeOrbitCamera(8.0, 47.0, distance, 42.0, 1.0, pitch, 30.0);
            auto source = makeTerrainGlobeSource(scheduler, loaders);
            source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f,
                                   1000.0f, 0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), 100000.0,
                                   cam.cameraPosition, MapCamera3dMode::ORBIT);
            CAPTURE(pitch, distance);
            CHECK(source->capturedTileCount() > 0);
        }
    }
}

TEST_CASE("Tiled2dMapSource keeps the near-camera terrain tile in a ground-level orbit view") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto source = makeTerrainGlobeSource(scheduler, loaders);
    auto conversionHelper = CoordinateConversionHelperInterface::independentInstance();

    // Use the production camera, including its distance clamp, FOV adjustment and vertical displacement.
    // These bearings keep the actual camera footprint inside Web Mercator's latitude range.
    constexpr double zoom = 27717.0;
    const float pitch = GENERATE(80.0f, 84.0f);
    const float bearing = GENERATE(0.0f, 90.0f, 270.0f);
    const Coord focus(CoordinateSystemIdentifiers::EPSG4326(), 7.91, 46.59, 0.0);
    const auto cam = makeProductionOrbitCamera(focus, zoom, pitch, bearing);
    const auto cameraFootprint = unitSphereCartesianToWgs84SurfaceForTest(cam.cameraPosition + cam.origin);
    const auto cameraFootprint3857 = conversionHelper->convert(CoordinateSystemIdentifiers::EPSG3857(), cameraFootprint);
    const auto focus3857 = conversionHelper->convert(CoordinateSystemIdentifiers::EPSG3857(), focus);
    CAPTURE(pitch, bearing, cameraFootprint.x, cameraFootprint.y);
    // This must exercise a different tile from the focus; equating the two would hide the regression.
    REQUIRE(std::hypot(cameraFootprint3857.x - focus3857.x, cameraFootprint3857.y - focus3857.y) > 100000.0);

    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1179.0f,
                           2556.0f, 0.0f, focus, (float)zoom,
                           cam.cameraPosition, MapCamera3dMode::ORBIT);
    REQUIRE(source->capturedTileCount() > 0);

    bool selectedCameraTile = false;
    for (const auto &layer : source->capturedLayers) {
        if (layer.targetZoomLevelOffset != 0) {
            continue; // A coarse parent fallback must not mask a missing selected tile.
        }
        for (const auto &tile : layer.visibleTiles) {
            const auto &bounds = tile.tileInfo.bounds;
            const double minX = std::min(bounds.topLeft.x, bounds.bottomRight.x);
            const double maxX = std::max(bounds.topLeft.x, bounds.bottomRight.x);
            const double minY = std::min(bounds.topLeft.y, bounds.bottomRight.y);
            const double maxY = std::max(bounds.topLeft.y, bounds.bottomRight.y);
            selectedCameraTile = selectedCameraTile ||
                                 (cameraFootprint3857.x >= minX && cameraFootprint3857.x <= maxX &&
                                  cameraFootprint3857.y >= minY && cameraFootprint3857.y <= maxY);
        }
    }
    CAPTURE(cameraFootprint3857.x, cameraFootprint3857.y);
    CHECK(selectedCameraTile);
}

TEST_CASE("Terrain screen precision bounds detail loss along the longer axis", "[terrain-lod]") {
    // At a grazing angle, one projected tile axis can collapse. The longer axis still
    // needs refinement if it exceeds 1.5 times the target size.
    CHECK(terrainScreenPrecisionMetric(300, 0, 100) == Catch::Approx(2));
    CHECK(terrainScreenPrecisionMetric(0, 300, 100) == Catch::Approx(2));
    CHECK(terrainScreenPrecisionMetric(150, 0, 100) == Catch::Approx(1));
    // Equal projected axes retain their usual precision requirement.
    CHECK(terrainScreenPrecisionMetric(100, 100, 100) == Catch::Approx(1));

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    for (double invalidLength : {nan, infinity, -infinity}) {
        CAPTURE(invalidLength);
        CHECK(terrainScreenPrecisionMetric(invalidLength, 100, 100) == infinity);
        CHECK(terrainScreenPrecisionMetric(100, invalidLength, 100) == infinity);
    }
    for (double invalidThreshold : {0.0, -0.0, -1.0, nan, infinity, -infinity}) {
        CAPTURE(invalidThreshold);
        CHECK(terrainScreenPrecisionMetric(100, 100, invalidThreshold) == infinity);
    }
}

TEST_CASE("Distant imagery demand stays bounded in a steep production orbit", "[terrain-lod]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto helper = CoordinateConversionHelperInterface::independentInstance();
    const Coord focus(4326, 7.91, 46.57, 0);
    const auto focus3857 = helper->convert(3857, focus);
    const auto source = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, true, 20);
    source->setDisplacedTerrainTileSelectionEnabled(false);
    // A 3000x1900 viewport at pitch 85 exposes a broad horizon while keeping nearby terrain large.
    const auto camera = makeProductionOrbitCamera(focus, 60000, 85, 0, -0.01f, std::nullopt, 3000, 1900, true);
    REQUIRE(camera.foregroundGround);
    const auto foreground3857 = helper->convert(3857, *camera.foregroundGround);
    source->onCameraChange(camera.viewMatrix, camera.projectionMatrix, camera.origin, camera.verticalFov,
                           camera.horizontalFov, 3000, 1900, 0, focus, 60000, camera.cameraPosition,
                           MapCamera3dMode::ORBIT);

    std::set<std::tuple<int, int, int>> uniqueSelected;
    size_t distantDetailedLeaves = 0;
    int foregroundLevel = -1;
    for (const auto &layer : source->capturedLayers) {
        for (const auto &entry : layer.visibleTiles) {
            const auto &tile = entry.tileInfo;
            uniqueSelected.emplace(tile.zoomIdentifier, tile.x, tile.y);
            if (layer.targetZoomLevelOffset != 0) continue;
            const auto &bounds = tile.bounds;
            const double minX = std::min(bounds.topLeft.x, bounds.bottomRight.x);
            const double maxX = std::max(bounds.topLeft.x, bounds.bottomRight.x);
            const double minY = std::min(bounds.topLeft.y, bounds.bottomRight.y);
            const double maxY = std::max(bounds.topLeft.y, bounds.bottomRight.y);
            const double centerX = (minX + maxX) / 2;
            const double centerY = (minY + maxY) / 2;
            distantDetailedLeaves += tile.zoomIdentifier >= 8 &&
                std::hypot(centerX - focus3857.x, centerY - focus3857.y) > 100000.0;
            if (foreground3857.x >= minX && foreground3857.x <= maxX &&
                foreground3857.y >= minY && foreground3857.y <= maxY) {
                foregroundLevel = std::max(foregroundLevel, tile.zoomIdentifier);
            }
        }
    }
    CAPTURE(uniqueSelected.size(), distantDetailedLeaves, foregroundLevel);
    CHECK(uniqueSelected.size() < 300);
    CHECK(distantDetailedLeaves < 160);
    CHECK(foregroundLevel >= 10);
}

TEST_CASE("Tiled2dMapSource terrain selection handles local regional and global orbit distances") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};

    for (const auto &[distance, pitch] : {std::pair{1.05, 78.0}, std::pair{1.4, 50.0}, std::pair{2.5, 25.0}}) {
        auto source = makeTerrainGlobeSource(scheduler, loaders);
        const auto cam = makeOrbitCamera(8.23, 46.8, distance, 42.0, 1.0, pitch, 25.0);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f,
                               1000.0f, 0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.23, 46.8, 0.0), 100000.0,
                               cam.cameraPosition, MapCamera3dMode::ORBIT);

        int minLevel = std::numeric_limits<int>::max();
        int maxLevel = std::numeric_limits<int>::min();
        std::unordered_set<Tiled2dMapTileInfo> uniqueTiles;
        for (const auto &layer : source->capturedLayers) {
            for (const auto &tile : layer.visibleTiles) {
                minLevel = std::min(minLevel, tile.tileInfo.zoomIdentifier);
                maxLevel = std::max(maxLevel, tile.tileInfo.zoomIdentifier);
                CHECK(uniqueTiles.insert(tile.tileInfo).second);
            }
        }

        CAPTURE(distance, pitch);
        REQUIRE(source->capturedTileCount() > 0);
        CHECK(minLevel >= 0);
        CHECK(maxLevel <= 6);
        CHECK(maxLevel >= minLevel);
    }
}

TEST_CASE("Tiled2dMapSource steep orbit camera keeps its displaced ground footprint selected") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto conversionHelper = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);

    for (double pitch : {72.0, 78.0, 84.0}) {
        const auto cam = makeOrbitCamera(8.0, 47.0, 1.05, 42.0, 1.0, pitch, -25.0);
        auto source = makeTerrainGlobeSource(scheduler, loaders);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f,
                               1000.0f, 0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), 100000.0,
                               cam.cameraPosition, MapCamera3dMode::ORBIT);

        const auto cameraSurfaceWgs84 = unitSphereCartesianToWgs84SurfaceForTest(cam.cameraPosition + cam.origin);
        const auto cameraGround = conversionHelper->convert(CoordinateSystemIdentifiers::EPSG3857(), cameraSurfaceWgs84);
        bool cameraGroundCovered = false;
        for (const auto &layer : source->capturedLayers) {
            for (const auto &tile : layer.visibleTiles) {
                cameraGroundCovered = cameraGroundCovered || coordsutil::checkRectContainsCoord(tile.tileInfo.bounds, cameraGround);
            }
        }

        CAPTURE(pitch, cameraSurfaceWgs84.x, cameraSurfaceWgs84.y);
        CHECK(cameraGroundCovered);
    }
}

namespace {

// A pyramid whose levels are not integer multiples of each other (2x2 -> 3x3 -> 5x5), as allowed
// by custom WMTS configurations.
class NonDoublingPyramidLayerConfig : public Tiled2dMapLayerConfig {
  public:
    int32_t getCoordinateSystemIdentifier() override { return CoordinateSystemIdentifiers::EPSG3857(); }

    std::string getTileUrl(int32_t x, int32_t y, int32_t t, int32_t zoom) override {
        return "test-data://tile/" + std::to_string(zoom) + "/" + std::to_string(x) + "/" + std::to_string(y);
    }

    std::vector<Tiled2dMapZoomLevelInfo> getZoomLevelInfos() override {
        const auto bounds = CoordinateSystemFactory::getEpsg3857System().bounds;
        const float worldWidth = std::abs(bounds.bottomRight.x - bounds.topLeft.x);
        return {
            Tiled2dMapZoomLevelInfo(500000000.0, worldWidth / 2.0f, 2, 2, 1, 0, bounds),
            Tiled2dMapZoomLevelInfo(250000000.0, worldWidth / 3.0f, 3, 3, 1, 1, bounds),
            Tiled2dMapZoomLevelInfo(125000000.0, worldWidth / 5.0f, 5, 5, 1, 2, bounds),
        };
    }

    std::vector<Tiled2dMapZoomLevelInfo> getVirtualZoomLevelInfos() override { return {}; }

    Tiled2dMapZoomInfo getZoomInfo() override {
        auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
        zoomInfo.adaptScaleToScreen = false;
        return zoomInfo;
    }

    std::string getLayerName() override { return "mock"; }

    std::optional<Tiled2dMapVectorSettings> getVectorSettings() override { return std::nullopt; }

    std::optional<::RectCoord> getBounds() override { return std::nullopt; }
};

} // namespace

TEST_CASE("Tiled2dMapSource refines non-doubling pyramids completely") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto mapConfig = MapConfig(CoordinateSystemFactory::getUnitSphereSystem());
    auto conversionHelper = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    auto source = std::make_shared<TerrainGlobeTestSource>(mapConfig, conversionHelper,
                                                           std::make_shared<NonDoublingPyramidLayerConfig>(), scheduler, loaders);

    const auto cam = makeOrbitCamera(/*longitude*/ 8.0, /*latitude*/ 47.0, /*cameraDistance*/ 1.2, /*fovyDeg*/ 42.0,
                                     /*aspect*/ 1.0);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f, 1000.0f,
                           0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), 100000.0, cam.cameraPosition,
                           MapCamera3dMode::ORBIT);

    REQUIRE(source->capturedTileCount() > 0);

    // The last row/column of the 3x3 and 5x5 levels is only reachable when children are derived
    // geometrically: integer tile-count ratios (3/2 == 1, 5/3 == 1) would never generate them.
    bool foundLastRowOrColumn = false;
    for (const auto &layer : source->capturedLayers) {
        std::unordered_set<Tiled2dMapTileInfo> uniqueTiles;
        for (const auto &tile : layer.visibleTiles) {
            const auto &info = tile.tileInfo;
            if (info.zoomIdentifier == 1) {
                CHECK(info.x >= 0);
                CHECK(info.x < 3);
                CHECK(info.y >= 0);
                CHECK(info.y < 3);
                foundLastRowOrColumn |= info.x == 2 || info.y == 2;
            } else if (info.zoomIdentifier == 2) {
                CHECK(info.x < 5);
                CHECK(info.y < 5);
                foundLastRowOrColumn |= info.x == 4 || info.y == 4;
            }
            // Every tile must be selected exactly once per layer.
            CHECK(uniqueTiles.insert(info).second);
        }
    }
    CHECK(foundLastRowOrColumn);
}

TEST_CASE("Tiled2dMapSource tile loading pause is independent of lifecycle pause") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto source = makeGlobeSource(scheduler, loaders);

    const auto cam = makeOrbitCamera(8.0, 47.0, 1.2, 42.0, 1.0);
    const auto focus = Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f, 1000.0f,
                           0.0f, focus, 100000.0, cam.cameraPosition, MapCamera3dMode::ORBIT);
    REQUIRE(source->capturedTileCount() > 0);

    source->setTileLoadingPaused(true);
    source->capturedLayers.clear();

    const auto cam2 = makeOrbitCamera(9.5, 46.0, 1.2, 42.0, 1.0);
    const auto focus2 = Coord(CoordinateSystemIdentifiers::EPSG4326(), 9.5, 46.0, 0.0);
    source->onCameraChange(cam2.viewMatrix, cam2.projectionMatrix, cam2.origin, cam2.verticalFov, cam2.horizontalFov, 1000.0f,
                           1000.0f, 0.0f, focus2, 100000.0, cam2.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(source->capturedLayers.empty());

    // A lifecycle resume (e.g. app foregrounding) must not cancel the debug pause.
    source->resume();
    source->onCameraChange(cam2.viewMatrix, cam2.projectionMatrix, cam2.origin, cam2.verticalFov, cam2.horizontalFov, 1000.0f,
                           1000.0f, 0.0f, focus2, 100000.0, cam2.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(source->capturedLayers.empty());

    // Conversely, ending the debug pause while lifecycle-paused must not resume tile selection.
    source->pause();
    source->setTileLoadingPaused(false);
    source->onCameraChange(cam2.viewMatrix, cam2.projectionMatrix, cam2.origin, cam2.verticalFov, cam2.horizontalFov, 1000.0f,
                           1000.0f, 0.0f, focus2, 100000.0, cam2.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(source->capturedLayers.empty());

    source->resume();
    source->onCameraChange(cam2.viewMatrix, cam2.projectionMatrix, cam2.origin, cam2.verticalFov, cam2.horizontalFov, 1000.0f,
                           1000.0f, 0.0f, focus2, 100000.0, cam2.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(source->capturedTileCount() > 0);
}

namespace {

struct PoseTestCamera {
    std::vector<float> viewMatrix;
    std::vector<float> projectionMatrix;
    Vec3D origin{0, 0, 0};
    Vec3D cameraPosition{0, 0, 0}; // origin-relative, as onCameraChange expects
    Vec3D cameraWorld{0, 0, 0};    // absolute unit-sphere position
    Vec3D forward{0, 0, 0};
    Vec3D up{0, 0, 0};
    Vec3D right{0, 0, 0};
    float verticalFov = 0;
    float horizontalFov = 0;
    Coord focus = Coord(CoordinateSystemIdentifiers::EPSG4326(), 0, 0, 0);
    double zoom = 0;
};

// Builds a first-person (pose) camera standing at the given position/altitude, heading north, pitched
// down from the horizontal by pitchDownDeg. Mirrors the pose branch of MapCamera3d::computeMatrices.
static PoseTestCamera makePoseCamera(double lonDeg, double latDeg, double altitudeMeters, double pitchDownDeg, double fovyDeg,
                                     double aspect, double farPlaneMeters, double screenDensityPpi, double widthPx, double headingDegrees = 0) {
    constexpr double R = 6378137.0;
    PoseTestCamera cam;

    const double lo = (lonDeg - 180.0) * M_PI / 180.0;
    const double la = (latDeg - 90.0) * M_PI / 180.0;
    const Vec3D n0(std::sin(la) * std::cos(lo), std::cos(la), -(std::sin(la) * std::sin(lo)));

    const Vec3D poleAxis(0.0, 1.0, 0.0);
    const Vec3D geographicNorth = Vec3DHelper::normalize(poleAxis - n0 * (poleAxis.x * n0.x + poleAxis.y * n0.y + poleAxis.z * n0.z));
    const Vec3D east = Vec3DHelper::crossProduct(geographicNorth, n0);
    const double heading = headingDegrees * M_PI / 180.0;
    const Vec3D north = geographicNorth * std::cos(heading) + east * std::sin(heading);

    const double p = pitchDownDeg * M_PI / 180.0;
    cam.forward = Vec3DHelper::normalize(north * std::cos(p) - n0 * std::sin(p));
    cam.up = Vec3DHelper::normalize(n0 * std::cos(p) + north * std::sin(p));
    cam.right = Vec3DHelper::normalize(Vec3DHelper::crossProduct(cam.forward, cam.up));

    const double h = altitudeMeters / R;
    cam.cameraWorld = n0 * (1.0 + h);
    cam.origin = n0;
    const Vec3D eye = cam.cameraWorld - cam.origin;
    cam.cameraPosition = eye;

    std::vector<double> view(16, 0.0);
    const Vec3D center = eye + cam.forward;
    MatrixD::setLookAtM(view, 0, eye.x, eye.y, eye.z, center.x, center.y, center.z, cam.up.x, cam.up.y, cam.up.z);

    std::vector<double> proj(16, 0.0);
    const double nearPlane = std::max(1.0, altitudeMeters * 0.1) / R;
    MatrixD::perspectiveM(proj, 0, fovyDeg, aspect, nearPlane, farPlaneMeters / R);

    cam.viewMatrix.assign(view.begin(), view.end());
    cam.projectionMatrix.assign(proj.begin(), proj.end());
    cam.verticalFov = (float)fovyDeg;
    cam.horizontalFov = (float)(2.0 * std::atan(std::tan(fovyDeg * M_PI / 360.0) * aspect) * 180.0 / M_PI);

    // Screen-center ground hit for focus/zoom, like getPoseSurfacePosition/getPoseDerivedZoom. A center
    // ray in the sky falls back to the camera footprint.
    const double cd = cam.cameraWorld.x * cam.forward.x + cam.cameraWorld.y * cam.forward.y + cam.cameraWorld.z * cam.forward.z;
    const double cc = Vec3DHelper::length(cam.cameraWorld) * Vec3DHelper::length(cam.cameraWorld);
    const double disc = cd * cd - (cc - 1.0);
    Vec3D focusWorld = n0;
    double centerDistance = altitudeMeters;
    if (disc >= 0.0) {
        const double t = -cd - std::sqrt(disc);
        if (t > 0.0) {
            focusWorld = cam.cameraWorld + cam.forward * t;
            centerDistance = t * R;
        }
    }
    cam.focus = unitSphereCartesianToWgs84SurfaceForTest(focusWorld);

    const double pixelsPerMeter = screenDensityPpi / 0.0254;
    const double horizontalFovRadians = cam.horizontalFov * M_PI / 180.0;
    cam.zoom = 2.0 * std::tan(horizontalFovRadians / 2.0) * std::max(centerDistance, 1.0) * pixelsPerMeter / widthPx;
    return cam;
}

} // namespace

TEST_CASE("Tiled2dMapSource steep camera view covers visible displaced ground") {
    struct Scene {
        double longitude, latitude, zoom;
        float pitch, bearing, displacement;
    };
    const std::array<Scene, 5> scenes{{
        {7.91, 46.59, 27717.035444, 84, 180, -0.01f},
        {8.59, 46.62, 73145.695064, 80, 180, -0.025f},
        {7.66, 45.98, 34123.673342, 84, 215, -0.01f},
        {7.835, 46.558, 34123.673342, 84, 95, -0.01f},
        {9.343, 47.249, 34123.673342, 84, 200, -0.01f},
    }};
    const int sceneIndex = GENERATE(0, 1, 2, 3, 4);
    const auto &scene = scenes[sceneIndex];
    const bool extraSteep = GENERATE(false, true);
    const float pitch = extraSteep ? 86.0f : scene.pitch;
    const double elevation = GENERATE(-500.0, 0.0, 9000.0);
    const auto cameraMode = GENERATE(MapCamera3dMode::ORBIT, MapCamera3dMode::POSE);
    CAPTURE(sceneIndex, pitch, elevation, cameraMode);

    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto source = makeTerrainGlobeSource(scheduler, loaders, false, 20);
    auto helper = CoordinateConversionHelperInterface::independentInstance();
    const Coord focus(CoordinateSystemIdentifiers::EPSG4326(), scene.longitude, scene.latitude, 0.0);
    auto cam = makeProductionOrbitCamera(focus, scene.zoom, pitch, scene.bearing, scene.displacement);
    if (cameraMode == MapCamera3dMode::POSE) {
        // Reuse the physical eye/view, with pose depth limits instead of orbit's depth-precision range.
        std::vector<float> poseProjection(16);
        Matrix::perspectiveM(poseProjection, 0, cam.verticalFov, 1179.0f / 2556.0f, 0.000001f,
                             30000000.0f / 6378137.0f);
        cam.projectionMatrix[10] = poseProjection[10];
        cam.projectionMatrix[14] = poseProjection[14];
    }
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1179, 2556, 0,
                           focus, scene.zoom, cam.cameraPosition, cameraMode);

    std::vector<std::array<double, 4>> tileRects;
    for (const auto &layer : source->capturedLayers) {
        if (layer.targetZoomLevelOffset != 0) {
            continue; // Parent fallbacks and offscreen camera-footprint tiles cannot prove image coverage.
        }
        for (const auto &tile : layer.visibleTiles) {
            const auto &bounds = tile.tileInfo.bounds;
            tileRects.push_back({std::min(bounds.topLeft.x, bounds.bottomRight.x), std::max(bounds.topLeft.x, bounds.bottomRight.x),
                                 std::min(bounds.topLeft.y, bounds.bottomRight.y),
                                 std::max(bounds.topLeft.y, bounds.bottomRight.y)});
        }
    }

    // Unproject the actual production matrices, including the asymmetric vertical displacement.
    CAPTURE(tileRects.size());
    std::vector<double> view(cam.viewMatrix.begin(), cam.viewMatrix.end());
    std::vector<double> projection(cam.projectionMatrix.begin(), cam.projectionMatrix.end());
    std::vector<double> vp(16), inverse(16);
    MatrixD::multiplyMM(vp, 0, projection, 0, view, 0);
    REQUIRE(MatrixD::invertM(inverse, 0, vp, 0));
    const Vec3D eye = cam.cameraPosition + cam.origin;
    const double radius = 1.0 + elevation / 6378137.0;
    const double eyeSquared = eye.x * eye.x + eye.y * eye.y + eye.z * eye.z;
    int groundRays = 0;
    int uncovered = 0;
    for (int iy = 0; iy <= 20; ++iy) {
        for (int ix = 0; ix <= 20; ++ix) {
            const double x = ix / 10.0 - 1.0, y = iy / 10.0 - 1.0;
            const auto nearPoint = MatrixD::multiply(inverse, Vec4D(x, y, -1, 1));
            const auto farPoint = MatrixD::multiply(inverse, Vec4D(x, y, 1, 1));
            const auto direction = Vec3DHelper::normalize(Vec3D(farPoint.x / farPoint.w - nearPoint.x / nearPoint.w,
                                                                farPoint.y / farPoint.w - nearPoint.y / nearPoint.w,
                                                                farPoint.z / farPoint.w - nearPoint.z / nearPoint.w));
            const double dot = eye.x * direction.x + eye.y * direction.y + eye.z * direction.z;
            const double discriminant = dot * dot - (eyeSquared - radius * radius);
            if (discriminant < 0.0) {
                continue; // Sky.
            }
            const double distance = -dot - std::sqrt(discriminant);
            if (distance <= 0.0) {
                continue;
            }
            const auto hit = helper->convert(CoordinateSystemIdentifiers::EPSG3857(),
                                             unitSphereCartesianToWgs84SurfaceForTest(eye + direction * distance));
            ++groundRays;
            const bool covered = std::any_of(tileRects.begin(), tileRects.end(), [&](const auto &rect) {
                return hit.x >= rect[0] && hit.x <= rect[1] && hit.y >= rect[2] && hit.y <= rect[3];
            });
            uncovered += !covered;
        }
    }
    CAPTURE(groundRays, uncovered);
    REQUIRE(groundRays > 0);
    CHECK(uncovered == 0);
}

TEST_CASE("Optional pitch limits preserve camera config until explicitly set", "[camera][gestures][tilt]") {
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                        std::make_shared<TestScheduler>(), 62.0f, true);
    auto camera = map->getCamera()->asMapCamera3d();
    REQUIRE(camera);
    auto config = camera->getCameraConfig();
    config.minZoom = 200000000.0f;
    config.maxZoom = 1000.0f;
    config.pitchInterpolationValues = CameraInterpolation({{0.0f, 25.0f}, {1.0f, 65.0f}});
    camera->setCameraConfig(config, std::nullopt, 200000000.0f, std::nullopt);
    CHECK_FALSE(camera->getMinPitch());
    CHECK_FALSE(camera->getMaxPitch());
    CHECK(camera->getPitch() == Catch::Approx(25));
    CHECK_FALSE(camera->isTiltGestureEnabled());
    camera->applyTiltGesture(100);
    CHECK(camera->getPitch() == Catch::Approx(25));
    map->getCamera()->setZoom(1000, false);
    CHECK(camera->getPitch() == Catch::Approx(65));

    camera->setPitchLimits(10, 40);
    CHECK(camera->isTiltGestureEnabled());
    CHECK(camera->getPitch() == Catch::Approx(40));
    config.pitchInterpolationValues = CameraInterpolation({{0.0f, 70.0f}});
    camera->setCameraConfig(config, std::nullopt, std::nullopt, std::nullopt);
    CHECK(camera->getPitch() == Catch::Approx(40));
    camera->setPitchLimits(30, 30);
    CHECK_FALSE(camera->isTiltGestureEnabled());
    CHECK(camera->getPitch() == Catch::Approx(30));
    camera->setPitchLimits(std::nullopt, 50);
    camera->setPitchLimits(10, std::nullopt);
    CHECK(camera->getMinPitch() == std::optional<float>(30));
    CHECK(camera->getMaxPitch() == std::optional<float>(30));
    camera->setPitchLimits(std::nullopt, std::nullopt);
    CHECK_FALSE(camera->getMinPitch());
    CHECK_FALSE(camera->getMaxPitch());
    CHECK(camera->getPitch() == Catch::Approx(70));
    CHECK_FALSE(camera->isTiltGestureEnabled());
    camera->applyTiltGesture(100);
    CHECK(camera->getPitch() == Catch::Approx(70));
}

TEST_CASE("Public camera tilt uses shared guards and interaction notifications", "[camera][gestures][tilt]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = map->getCamera()->asMapCamera3d();
    REQUIRE(camera);
    auto listener = std::make_shared<CapturingCameraListener>();
    map->getCamera()->addListener(listener);
    CHECK_FALSE(camera->isTiltGestureEnabled());
    camera->setPitchLimits(0, 70);
    camera->setPitch(40);
    CHECK(camera->isTiltGestureEnabled());
    camera->applyTiltGesture(20);
    CHECK(camera->getPitch() == Catch::Approx(36));
    CHECK(listener->interactions == 1);
    camera->applyTiltGesture(-1000);
    CHECK(camera->getPitch() == Catch::Approx(70));
    CHECK(listener->interactions == 2);
    for (float delta : {0.f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                        -std::numeric_limits<float>::infinity()}) {
        camera->applyTiltGesture(delta);
        CHECK(camera->getPitch() == Catch::Approx(70));
        CHECK(listener->interactions == 2);
    }
    SECTION("frozen") { map->getCamera()->freeze(true); }
    SECTION("fixed pitch") { camera->setPitchLimits(70, 70); }
    SECTION("pose") {
        camera->setPoseCamera(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8, 47, 1000), 0, 0, 0, 60);
    }
    SECTION("custom view") {
        camera->setCustomViewMatrix({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    }
    CHECK_FALSE(camera->isTiltGestureEnabled());
    const auto interactionsBeforeDisabledTilt = listener->interactions;
    camera->applyTiltGesture(20);
    CHECK(camera->getPitch() == Catch::Approx(70));
    CHECK(listener->interactions == interactionsBeforeDisabledTilt);
}

TEST_CASE("MapCamera3d handles two-finger rotation like the 2D camera", "[camera][gestures]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    camera->setPitchLimits(0.0f, 90.0f);
    camera->setCameraConfig(Camera3dConfig("gesture_test", true, std::nullopt, 0, 200000000.0f, 1000.0f,
                                         CameraInterpolation({{0.0f, 40.0f}, {1.0f, 40.0f}}),
                                         CameraInterpolation({{0.0f, -0.01f}, {1.0f, -0.01f}})),
                            std::nullopt, std::nullopt, std::nullopt);
    camera->moveToCenterPositionZoom(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), 100000.0, false);
    camera->setRotation(0.0f, false);
    camera->clearTouch();
    auto listener = std::make_shared<CapturingCameraListener>();
    camera->addListener(listener);

    // Off-center midpoint also exercises the existing geographic gesture anchor.
    const Vec2F midpoint{600.0f, 650.0f};
    const auto fingers = [&](double degrees, double radius = 100.0) {
        const float dx = radius * std::cos(degrees * M_PI / 180.0);
        const float dy = radius * std::sin(degrees * M_PI / 180.0);
        return std::vector<Vec2F>{{midpoint.x + dx, midpoint.y + dy}, {midpoint.x - dx, midpoint.y - dy}};
    };
    const auto move = [&](double from, double to) { return camera->onTwoFingerMove(fingers(from), fingers(to)); };

    SECTION("threshold, direction, wraparound and rotation notifications") {
        const double direction = GENERATE(-1.0, 1.0);
        const float initialBearing = GENERATE(0.0f, 355.0f);
        camera->setRotation(initialBearing, false);
        camera->clearTouch();
        listener->rotations.clear();
        camera->updateMatrices();
        const auto anchor = camera->coordFromScreenPosition(midpoint);
        REQUIRE(anchor.systemIdentifier != -1);
        const double initialZoom = camera->getZoom();
        REQUIRE(move(0, direction * 10));
        CHECK(camera->getRotation() == Catch::Approx(initialBearing));
        REQUIRE(move(direction * 10, direction * 25));
        CHECK(camera->getRotation() == Catch::Approx(initialBearing));
        CHECK(listener->rotations.empty());
        REQUIRE(move(direction * 25, direction * 35));
        const double expected = std::fmod(initialBearing + direction * 10 + 360.0, 360.0);
        CHECK(camera->getRotation() == Catch::Approx(expected).margin(0.001));
        REQUIRE(listener->rotations.size() == 1);
        CHECK(listener->rotations.back() == Catch::Approx(expected).margin(0.001));
        CHECK(camera->getZoom() == Catch::Approx(initialZoom).epsilon(0.00001));
        camera->updateMatrices();
        const auto anchorScreen = camera->screenPosFromCoord(anchor);
        CHECK(anchorScreen.x == Catch::Approx(midpoint.x).margin(1.0));
        CHECK(anchorScreen.y == Catch::Approx(midpoint.y).margin(1.0));

        camera->clearTouch();
        REQUIRE(move(0, direction * 5));
        REQUIRE(move(direction * 5, direction * 10));
        CHECK(camera->getRotation() == Catch::Approx(expected).margin(0.001));
        CHECK(listener->rotations.size() == 1);
    }

    SECTION("an empty DEM provider uses the ellipsoid anchor") {
        camera->setTerrainElevationProvider(makeCameraElevationProvider(map->getCoordinateConverterHelper(), std::nullopt));
        camera->updateMatrices();
        const auto anchor = camera->coordFromScreenPosition(midpoint);
        REQUIRE(anchor.systemIdentifier != -1);
        REQUIRE(move(0, 25));
        REQUIRE(move(25, 35));
        const auto projected = camera->screenPosFromCoord(anchor);
        CHECK(projected.x == Catch::Approx(midpoint.x).margin(0.25));
        CHECK(projected.y == Catch::Approx(midpoint.y).margin(0.25));
    }

    SECTION("finger angle wraparound does not jump the camera bearing") {
        REQUIRE(move(-80, -105));
        REQUIRE(move(-105, -115));
        CHECK(camera->getRotation() == Catch::Approx(350).margin(0.001));
    }

    SECTION("rotation can be disabled without disabling pinch zoom") {
        camera->setRotationEnabled(false);
        const double initialZoom = camera->getZoom();
        REQUIRE(move(0, 25));
        REQUIRE(camera->onTwoFingerMove(fingers(25), fingers(35, 120)));
        CHECK(camera->getRotation() == Catch::Approx(0));
        CHECK(camera->getZoom() < initialZoom);
        CHECK(listener->rotations.empty());
    }

    SECTION("a zoom-dominant gesture cannot subsequently activate rotation") {
        REQUIRE(camera->onTwoFingerMove(fingers(0, 100), fingers(0, 200)));
        REQUIRE(move(0, 25));
        REQUIRE(move(25, 35));
        CHECK(camera->getRotation() == Catch::Approx(0));
        CHECK(listener->rotations.empty());
    }

    SECTION("incomplete or coincident touches do not corrupt the camera") {
        CHECK_FALSE(camera->onTwoFingerMove({}, fingers(0)));
        CHECK_FALSE(camera->onTwoFingerMove(fingers(0), {}));
        CHECK_FALSE(camera->onTwoFingerMove({midpoint, midpoint}, fingers(0)));
        CHECK_FALSE(camera->onTwoFingerMove(fingers(0), {midpoint, midpoint}));
        CHECK(std::isfinite(camera->getZoom()));
        CHECK(camera->getRotation() == Catch::Approx(0));
    }

    SECTION("frozen camera rejects the gesture") {
        camera->freeze(true);
        CHECK_FALSE(move(0, 25));
        CHECK_FALSE(move(25, 35));
        CHECK(camera->getRotation() == Catch::Approx(0));
        CHECK(listener->rotations.empty());
    }

    SECTION("pose camera keeps its externally supplied heading") {
        camera->setPoseCamera(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 1000.0), 45.0f, 30.0f, 0.0f,
                              60.0f);
        listener->rotations.clear();
        REQUIRE(move(0, 25));
        REQUIRE(move(25, 35));
        CHECK(camera->getRotation() == Catch::Approx(45));
        CHECK(listener->rotations.empty());
    }
}

TEST_CASE("MapCamera3d keeps an elevated gesture anchor fixed in steep views", "[camera][gestures][terrain]") {
    const float pitch = GENERATE(40.0f, 65.0f, 80.0f);
    const double elevation = GENERATE(-100.0, 500.0, 3000.0);
    const double direction = GENERATE(-1.0, 1.0);
    const bool slopedTerrain = GENERATE(false, true);
    CAPTURE(pitch, elevation, direction, slopedTerrain);
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    renderingContext->setViewportSize({1179, 2556});
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    camera->setPitchLimits(0.0f, 90.0f);
    camera->setCameraConfig(Camera3dConfig("terrain_gesture", true, std::nullopt, 0, 200000000.0f, 1000.0f,
                                         CameraInterpolation({{0.0f, pitch}}), CameraInterpolation({{0.0f, -0.01f}})),
                            std::nullopt, std::nullopt, std::nullopt);
    auto provider = makeCameraElevationProvider(map->getCoordinateConverterHelper(), elevation);
    if (slopedTerrain) {
        std::vector<float> elevations;
        for (double offset : {-200.0, -100.0, 100.0, 200.0}) elevations.push_back((elevation + offset) / 6378137.0);
        auto grid = std::make_shared<CpuElevationGrid>(std::move(elevations), 2, 2);
        const auto bounds = RectCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), 7.835, 47.19, 0),
                                     Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.235, 46.79, 0));
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1),
                                             std::make_shared<CameraTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
        provider->onTilesUpdated(tiles);
    }
    camera->setTerrainElevationProvider(provider);
    camera->moveToCenterPositionZoom(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), 100000.0, false);
    camera->setRotation(355.0f, false);
    camera->clearTouch();
    camera->updateMatrices();

    // Known terrain point, not the sea-level coordinate beneath its screen pixel.
    const Coord anchor(CoordinateSystemIdentifiers::EPSG4326(), 8.035, 46.99, elevation);
    auto midpoint = camera->screenPosFromCoord(anchor);
    REQUIRE(midpoint.x > 100);
    REQUIRE(midpoint.x < 1079);
    REQUIRE(midpoint.y > 100);
    REQUIRE(midpoint.y < 2456);
    const auto fingers = [](const Vec2F &middle, double degrees, double radius) {
        const float dx = radius * std::cos(degrees * M_PI / 180.0);
        const float dy = radius * std::sin(degrees * M_PI / 180.0);
        return std::vector<Vec2F>{{middle.x + dx, middle.y + dy}, {middle.x - dx, middle.y - dy}};
    };
    auto oldFingers = fingers(midpoint, 0, 150);
    for (int step = 1; step <= 25; ++step) {
        // Mix pan and pinch with rotation, as real finger input does.
        midpoint.x += 0.7f;
        midpoint.y += 0.3f;
        const auto newFingers = fingers(midpoint, direction * step * 5.0, 150 + step);
        REQUIRE(camera->onTwoFingerMove(oldFingers, newFingers));
        const auto projected = camera->screenPosFromCoord(anchor); // No manual matrix refresh in the test.
        CAPTURE(step, midpoint.x, midpoint.y, projected.x, projected.y);
        CHECK(projected.x == Catch::Approx(midpoint.x).margin(0.75));
        CHECK(projected.y == Catch::Approx(midpoint.y).margin(0.75));
        oldFingers = newFingers;
        if (step == 13) {
            // A more detailed DEM arriving must not select a different anchor mid-gesture.
            camera->setTerrainElevationProvider(makeCameraElevationProvider(map->getCoordinateConverterHelper(), elevation + 200));
        }
    }
    CHECK(std::abs(std::remainder(camera->getRotation() - 355.0, 360.0)) > 90.0);

    // The next gesture must pick the newly loaded height rather than reuse the old anchor.
    camera->clearTouch();
    const Coord nextAnchor(anchor.systemIdentifier, anchor.x, anchor.y, elevation + 200);
    midpoint = camera->screenPosFromCoord(nextAnchor);
    REQUIRE(camera->onTwoFingerMove(fingers(midpoint, 0, 150), fingers(midpoint, 25, 150)));
    REQUIRE(camera->onTwoFingerMove(fingers(midpoint, 25, 150), fingers(midpoint, 35, 150)));
    const auto projected = camera->screenPosFromCoord(nextAnchor);
    CHECK(projected.x == Catch::Approx(midpoint.x).margin(0.75));
    CHECK(projected.y == Catch::Approx(midpoint.y).margin(0.75));
}

TEST_CASE("MapCamera3d keeps an elevated point beneath a one-finger drag", "[camera][gestures][terrain]") {
    const float pitch = GENERATE(40.0f, 80.0f);
    const double elevation = GENERATE(500.0, 3000.0);
    const double zoom = GENERATE(1500.0, 100000.0);
    CAPTURE(pitch, elevation, zoom);
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    renderingContext->setViewportSize({1179, 2556});
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    camera->setPitchLimits(0.0f, 90.0f);
    camera->setCameraConfig(Camera3dConfig("one_finger_terrain", true, std::nullopt, 0, 200000000.0f, 1000.0f,
                                         CameraInterpolation({{0.0f, pitch}}), CameraInterpolation({{0.0f, -0.01f}})),
                            std::nullopt, std::nullopt, std::nullopt);
    camera->setDepthRenderingRequired(camera.get(), true);
    camera->setTerrainElevationProvider(makeCameraElevationProvider(map->getCoordinateConverterHelper(), elevation));
    const Coord anchor(CoordinateSystemIdentifiers::EPSG4326(), 8.035, 46.99, elevation);
    const Coord focus = zoom < 10000.0 ? anchor : Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0);
    camera->moveToCenterPositionZoom(focus, zoom, false);
    camera->setRotation(355.0f, false);
    camera->clearTouch();
    camera->updateMatrices();

    auto finger = camera->screenPosFromCoord(anchor);
    REQUIRE(finger.x > 100);
    REQUIRE(finger.x < 1079);
    REQUIRE(finger.y > 100);
    REQUIRE(finger.y < 2456);
    const auto picked = camera->gestureAnchorFromScreenPosition(finger);
    CAPTURE(picked.x, picked.y, picked.z);
    CHECK(picked.z == Catch::Approx(anchor.z).margin(20.0));
    REQUIRE(camera->onTouchDown(finger));
    for (int step = 1; step <= 15; ++step) {
        const Vec2F delta{3.0f, 1.0f};
        finger.x += delta.x;
        finger.y += delta.y;
        REQUIRE(camera->onMove(delta, true, false));
        const auto projected = camera->screenPosFromCoord(anchor);
        CAPTURE(step, finger.x, finger.y, projected.x, projected.y);
        CHECK(projected.x == Catch::Approx(finger.x).margin(0.75));
        CHECK(projected.y == Catch::Approx(finger.y).margin(0.75));
        if (step == 8 && zoom >= 10000.0) {
            camera->setTerrainElevationProvider(makeCameraElevationProvider(map->getCoordinateConverterHelper(), elevation + 200));
        }
    }
}

TEST_CASE("MapCamera3d one-finger drag holds a nearby narrow summit", "[camera][gestures][terrain]") {
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    renderingContext->setViewportSize({1179, 2556});
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    camera->setPitchLimits(0.0f, 90.0f);
    camera->setCameraConfig(Camera3dConfig("nearby_summit", true, std::nullopt, 0, 200000000.0f, 100.0f,
                                         CameraInterpolation({{0.0f, 80.0f}}), CameraInterpolation({{0.0f, -0.01f}})),
                            std::nullopt, std::nullopt, std::nullopt);
    camera->setDepthRenderingRequired(camera.get(), true);
    const auto converter = map->getCoordinateConverterHelper();
    camera->setTerrainElevationProvider(makeCameraElevationProvider(converter, 1000.0));
    auto peakProvider = std::make_shared<Tiled2dMapElevationProvider>(converter, 1.0, RasterDemEncoding::TERRARIUM);
    auto grid = std::make_shared<CpuElevationGrid>(std::vector<float>{
        1000.0f / 6378137.0f, 1000.0f / 6378137.0f, 1000.0f / 6378137.0f,
        1000.0f / 6378137.0f, 3000.0f / 6378137.0f, 1000.0f / 6378137.0f,
        1000.0f / 6378137.0f, 1000.0f / 6378137.0f, 1000.0f / 6378137.0f}, 3, 3);
    const RectCoord bounds(Coord(4326, 8.034, 46.991, 0), Coord(4326, 8.036, 46.989, 0));
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1),
                                         std::make_shared<CameraTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    peakProvider->onTilesUpdated(tiles);
    camera->setTerrainElevationProvider(peakProvider);

    const Coord summit(4326, 8.035, 46.99, 3000.0);
    REQUIRE(camera->terrainElevationMeters(summit).has_value());
    CHECK(*camera->terrainElevationMeters(summit) == Catch::Approx(3000.0).margin(1.0));
    camera->moveToCenterPositionZoom(Coord(4326, 8.0349, 46.9899, 3000.0), 100.0, false);
    camera->setRotation(355.0f, false);
    camera->clearTouch();
    camera->updateMatrices();
    auto finger = camera->screenPosFromCoord(summit);
    REQUIRE(finger.x > 100);
    REQUIRE(finger.x < 1079);
    REQUIRE(finger.y > 100);
    REQUIRE(finger.y < 2456);
    const auto picked = camera->gestureAnchorFromScreenPosition(finger);
    CAPTURE(picked.x, picked.y, picked.z);
    CHECK(picked.z == Catch::Approx(summit.z).margin(20.0));
    REQUIRE(camera->onTouchDown(finger));
    for (int step = 1; step <= 15; ++step) {
        const Vec2F delta{3.0f, 1.0f};
        finger.x += delta.x;
        finger.y += delta.y;
        REQUIRE(camera->onMove(delta, true, false));
        const auto projected = camera->screenPosFromCoord(summit);
        CAPTURE(step, finger.x, finger.y, projected.x, projected.y);
        CHECK(projected.x == Catch::Approx(finger.x).margin(0.75));
        CHECK(projected.y == Catch::Approx(finger.y).margin(0.75));
    }
}

TEST_CASE("MapCamera3d falls back across terrain elevation providers") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);

    const auto conversionHelper = map->getCoordinateConverterHelper();
    const auto lowerProvider = makeCameraElevationProvider(conversionHelper, 100.0);
    const auto higherProvider = makeCameraElevationProvider(conversionHelper, 200.0);
    const auto emptyProvider = makeCameraElevationProvider(conversionHelper, std::nullopt);
    const Coord samplePoint(CoordinateSystemIdentifiers::EPSG4326(), 0.0, 0.0, 0.0);
    const auto elevationReference = higherProvider->getElevationFor(RectCoord(samplePoint, samplePoint));
    REQUIRE(elevationReference);
    const auto initialRevision = camera->terrainElevationRevision();
    const auto resetPose = [&] {
        camera->setPoseCamera(Coord(CoordinateSystemIdentifiers::EPSG4326(), 0.0, 0.0, 0.0), 0.0f, 0.0f, 0.0f, 60.0f);
        return camera->getPoseCameraPosition()->z;
    };

    camera->setTerrainElevationProvider(lowerProvider);
    CHECK(camera->terrainElevationRevision() != initialRevision);
    camera->setTerrainElevationProvider(higherProvider);
    CHECK(resetPose() == Catch::Approx(220.0).margin(0.01));
    const auto snapshot = camera->terrainElevationTiles();
    REQUIRE(snapshot.size() == 2);
    CHECK(snapshot.front().cpuGrid->sample(.5, .5) * 6378137.0 == Catch::Approx(200.0));
    CHECK(snapshot.back().cpuGrid->sample(.5, .5) * 6378137.0 == Catch::Approx(100.0));

    camera->clearTerrainElevationProvider(higherProvider);
    CHECK(resetPose() == Catch::Approx(120.0).margin(0.01));
    higherProvider->onTilesUpdated({});
    CHECK(snapshot.front().cpuGrid->sample(.5, .5) * 6378137.0 == Catch::Approx(200.0));
    REQUIRE(camera->terrainElevationTiles().size() == 1);

    camera->setTerrainElevationProvider(emptyProvider);
    CHECK(resetPose() == Catch::Approx(120.0).margin(0.01));

    const auto loadedRevision = camera->terrainElevationRevision();
    emptyProvider->onTilesUpdated({});
    CHECK(camera->terrainElevationRevision() == loadedRevision);
}

TEST_CASE("MapCamera3d pose zoom follows terrain clearance near the horizon", "[pose]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);

    const auto terrain = makeCameraElevationProvider(map->getCoordinateConverterHelper(), 400.0);
    camera->setTerrainElevationProvider(terrain);
    const Coord eye(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 420.0);
    const auto zoomAtPitch = [&](float pitch) {
        camera->setPoseCamera(eye, 0.0f, pitch, 0.0f, 72.0f);
        return camera->getZoom();
    };

    const auto lookingDown = zoomAtPitch(-60.0f);
    const auto nearHorizon = zoomAtPitch(-1.0f);
    const auto aboveHorizon = zoomAtPitch(1.0f);
    CHECK(lookingDown > 0.0);
    CHECK(nearHorizon <= lookingDown * 2.1);
    CHECK(aboveHorizon <= lookingDown * 2.1);
    CHECK(nearHorizon == Catch::Approx(aboveHorizon).epsilon(0.05));

    auto parentGrid = std::make_shared<CpuElevationGrid>(std::vector<float>{400.0f / 6378137.0f}, 1, 1);
    const auto parentBounds = RectCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0.0),
                                        Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, -90.0, 0.0));
    const auto childBounds = RectCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), 0.0, 90.0, 0.0),
                                       Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, 0.0, 0.0));
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    const auto texture = std::make_shared<CameraTestTextureHolder>();
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(parentBounds, 0, 0, 0, 0, 0), 1),
                                          texture, {}, TileState::VISIBLE, 1, nullptr, parentGrid));
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(childBounds, 1, 0, 0, 1, 0), 1),
                                          texture, {}, TileState::VISIBLE, 1, nullptr, nullptr));
    terrain->onTilesUpdated(tiles);

    // The child is drawable, but its CPU elevation has not arrived yet.
    // Zoom must continue to use the parent grid rather than sea level.
    CHECK(zoomAtPitch(-1.0f) == Catch::Approx(nearHorizon).epsilon(0.05));
}

TEST_CASE("Pose zoom cache follows new terrain grids and provider removal", "[pose][terrain]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto context = std::make_shared<CameraTestRenderingContext>();
    const auto scene = SceneInterface::create(nullptr, nullptr, context);
    const auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    const auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    const auto provider = makeCameraElevationProvider(map->getCoordinateConverterHelper(), 400);
    camera->setTerrainElevationProvider(provider);
    camera->setPoseCamera(Coord(4326, 8, 47, 1000), 0, -1, 0, 72);
    const double originalZoom = camera->getZoom();
    CHECK(camera->getZoom() == originalZoom);

    const auto bounds = CoordinateSystemFactory::getEpsg4326System().bounds;
    const auto grid = std::make_shared<CpuElevationGrid>(std::vector<float>{800.0f / 6378137.0f}, 1, 1);
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 2),
                                         std::make_shared<CameraTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    // The pose has not moved. Only the DEM revision changed: clearance fell from 600 m to 200 m.
    CHECK(camera->getPoseCameraPosition()->z == Catch::Approx(1000));
    const double updatedZoom = camera->getZoom();
    CHECK(updatedZoom < originalZoom * 0.5);
    CHECK(camera->getZoom() == updatedZoom);
    camera->clearTerrainElevationProvider(provider);
    CHECK(camera->getZoom() == Catch::Approx(originalZoom));
    camera->setTerrainElevationProvider(provider);
    CHECK(camera->getZoom() == Catch::Approx(updatedZoom));
}

TEST_CASE("A throttled pose DEM revision requests a frame to pick it up", "[pose][terrain]") {
    class Frames final : public MapCallbackInterface {
      public:
        int requests = 0;
        void invalidate() override { ++requests; }
        void onMapResumed() override {}
    };
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    const auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    const auto frames = std::make_shared<Frames>();
    map->setCallbackHandler(frames);
    const auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    const auto provider = makeCameraElevationProvider(map->getCoordinateConverterHelper(), 400);
    camera->setTerrainElevationProvider(provider);
    camera->setPoseCamera(Coord(4326, 8, 47, 1000), 0, -1, 0, 72);
    camera->update(); // notifies the current DEM revision and starts the throttle window

    // A new DEM revision inside the window is not notified yet, but an idle map must still draw a frame
    // that notifies it once the window ends.
    const auto grid = std::make_shared<CpuElevationGrid>(std::vector<float>{800.0f / 6378137.0f}, 1, 1);
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(CoordinateSystemFactory::getEpsg4326System().bounds, 0, 0, 0, 0, 0), 2),
        std::make_shared<CameraTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    map->resetIsInvalidated();
    const int requestsBefore = frames->requests;
    camera->update();
    CHECK(frames->requests > requestsBefore);
    map->destroy();
}

TEST_CASE("MapCamera3d applies calibrated projection atomically with a pose") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);

    auto listener = std::make_shared<CapturingCameraListener>();
    camera->addListener(listener);

    std::vector<float> calibratedProjection(16, 0.0f);
    Matrix::perspectiveM(calibratedProjection, 0, 52.0f, 1.0f, 0.000001f, 1.0f);
    calibratedProjection[8] = 0.125f;
    calibratedProjection[9] = -0.25f;
    camera->setPoseCameraWithProjection(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 1000.0), 10.0f, 5.0f, 0.0f, 52.0f,
                                        calibratedProjection);

    REQUIRE(listener->projection.size() == calibratedProjection.size());
    for (size_t i = 0; i < calibratedProjection.size(); ++i) {
        if (i != 10 && i != 14)
            CHECK(listener->projection[i] == Catch::Approx(calibratedProjection[i]));
    }

    camera->setPoseCamera(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 1000.0), 10.0f, 5.0f, 0.0f, 52.0f);
    CHECK(listener->projection[8] == Catch::Approx(0.0f));
    CHECK(listener->projection[9] == Catch::Approx(0.0f));
}

TEST_CASE("MapCamera3d clears only pose-scoped projections on return to orbit") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    auto listener = std::make_shared<CapturingCameraListener>();
    camera->addListener(listener);
    camera->setCameraMode(MapCamera3dMode::ORBIT);
    const auto orbitProjection = listener->projection;

    std::vector<float> calibratedProjection(16, 0.0f);
    Matrix::perspectiveM(calibratedProjection, 0, 52.0f, 1.0f, 0.000001f, 1.0f);
    calibratedProjection[8] = 0.125f;
    calibratedProjection[9] = -0.25f;
    camera->setPoseCameraWithProjection(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 1000.0), 10.0f, 5.0f, 0.0f, 52.0f,
                                        calibratedProjection);

    auto expectedProjection = orbitProjection;
    SECTION("clearPoseCamera restores the orbit projection") {
        camera->clearPoseCamera();
    }
    SECTION("direct mode changes restore the orbit projection") {
        camera->setCameraMode(MapCamera3dMode::ORBIT);
    }
    SECTION("explicit custom projections remain independent of pose mode") {
        camera->setCustomProjectionMatrix(calibratedProjection);
        expectedProjection.assign(calibratedProjection.begin(), calibratedProjection.end());
        camera->clearPoseCamera();
    }
    REQUIRE(listener->projection.size() == expectedProjection.size());
    for (size_t i = 0; i < expectedProjection.size(); ++i) {
        if (i != 10 && i != 14)
            CHECK(listener->projection[i] == Catch::Approx(expectedProjection[i]));
    }
}


TEST_CASE("Flat pose detail survives horizon pitch changes without excessive demand", "[flat-pose]") {
    const double pitch = GENERATE(30.0, 0.0, -10.0);
    const bool arProjection = GENERATE(false, true);
    const bool masks = GENERATE(false, true);
    const auto scheduler = std::make_shared<TestScheduler>();
    auto source = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, masks, 20);
    source->setDisplacedTerrainTileSelectionEnabled(false);
    auto cam = makePoseCamera(8.0, 47.0, 430, pitch, 72, 1179.0 / 2556, 2000000, 460, 1179);
    if (arProjection) {
        cam.projectionMatrix[10] = -1.0f;
        cam.projectionMatrix[14] = float(-0.1 / 6378137.0);
    }
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                          1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    const auto helper = CoordinateConversionHelperInterface::independentInstance();
    // This ground point stays in the viewport for all three pitches, about 5.6 km ahead.
    const auto target = helper->convert(CoordinateSystemIdentifiers::EPSG3857(),
                                       Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.05, 0));
    int targetLevel = -1;
    size_t leafCount = 0;
    std::set<int> levels;
    for (const auto &layer : source->capturedLayers) {
        if (layer.targetZoomLevelOffset != 0) continue;
        for (const auto &entry : layer.visibleTiles) {
            ++leafCount;
            const auto &tile = entry.tileInfo;
            levels.insert(tile.zoomIdentifier);
            const auto &b = tile.bounds;
            if (target.x >= std::min(b.topLeft.x, b.bottomRight.x) && target.x <= std::max(b.topLeft.x, b.bottomRight.x) &&
                target.y >= std::min(b.topLeft.y, b.bottomRight.y) && target.y <= std::max(b.topLeft.y, b.bottomRight.y)) {
                targetLevel = std::max(targetLevel, tile.zoomIdentifier);
            }
        }
    }
    CAPTURE(pitch, arProjection, masks, targetLevel, levels, leafCount);
    // z14 is about 1.7 km wide here; a multi-kilometre coarse tile cannot supply this view's detail.
    CHECK(targetLevel >= 14);
    CHECK(levels.size() > 1);
    CHECK(leafCount < 1000);
    CHECK(source->retainsLoadedTileUntilReplacementReady());
}

TEST_CASE("Flat sources restore orbit selection after leaving pose mode", "[flat-pose]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto source = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, false, 16);
    const auto reference = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, false, 16);
    source->setDisplacedTerrainTileSelectionEnabled(false);
    reference->setDisplacedTerrainTileSelectionEnabled(false);
    const auto cam = makePoseCamera(8, 47, 430, 5, 72, 1179.0 / 2556, 2000000, 460, 1179);
    const auto select = [&](const auto &target, MapCamera3dMode mode) {
        target->capturedLayers.clear();
        target->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                              1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, mode);
        std::set<std::tuple<int, int, int>> tiles;
        for (const auto &layer : target->capturedLayers) if (layer.targetZoomLevelOffset == 0) {
            for (const auto &tile : layer.visibleTiles) {
                tiles.emplace(tile.tileInfo.zoomIdentifier, tile.tileInfo.x, tile.tileInfo.y);
            }
        }
        return tiles;
    };
    const auto orbit = select(reference, MapCamera3dMode::ORBIT);
    REQUIRE_FALSE(orbit.empty());
    const auto pose = select(source, MapCamera3dMode::POSE);
    REQUIRE_FALSE(pose.empty());
    CHECK(source->retainsLoadedTileUntilReplacementReady());
    CHECK(select(source, MapCamera3dMode::ORBIT) == orbit);
    CHECK_FALSE(source->retainsLoadedTileUntilReplacementReady());
    CHECK_FALSE(select(source, MapCamera3dMode::POSE).empty());
    CHECK(source->retainsLoadedTileUntilReplacementReady());
    // Changing elevation while staying in pose must not switch back to the old flat selector.
    source->setDisplacedTerrainTileSelectionEnabled(true);
    source->setDisplacedTerrainTileSelectionEnabled(false);
    CHECK(select(source, MapCamera3dMode::POSE) != orbit);
}

TEST_CASE("Tiled2dMapSource flat pose view covers all visible ground") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    auto helper = CoordinateConversionHelperInterface::independentInstance();

    const double width = 1000.0, height = 1000.0;
    const double altitude = GENERATE(1500.0, 8000.0);
    const double pitchDown = GENERATE(0.5, 3.0, 30.0);
    const bool displacedTerrain = GENERATE(false, true);
    CAPTURE(altitude, pitchDown, displacedTerrain);

    auto mapConfig = MapConfig(CoordinateSystemFactory::getUnitSphereSystem());
    auto conversionHelper = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    auto source = std::make_shared<GlobeTestSource>(mapConfig, conversionHelper, createTestLayerConfig(10), scheduler, loaders);

    source->setDisplacedTerrainTileSelectionEnabled(displacedTerrain);

    const auto cam = makePoseCamera(8.0, 47.0, altitude, pitchDown, 60.0, width / height, 4000000.0, 62.0, width);

    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, (float)width,
                           (float)height, (float)cam.focus.z, cam.focus, (float)cam.zoom, cam.cameraPosition,
                           MapCamera3dMode::POSE);
    REQUIRE(source->capturedTileCount() > 0);

    // Only leaf tiles prove coverage; coarse parent fallbacks can conceal selection holes.
    std::vector<std::array<double, 4>> tileRects;
    for (const auto &layer : source->capturedLayers) {
        if (layer.targetZoomLevelOffset != 0) {
            continue;
        }
        for (const auto &tile : layer.visibleTiles) {
            const auto &b = tile.tileInfo.bounds;
            tileRects.push_back({std::min(b.topLeft.x, b.bottomRight.x), std::max(b.topLeft.x, b.bottomRight.x),
                                 std::min(b.topLeft.y, b.bottomRight.y), std::max(b.topLeft.y, b.bottomRight.y)});
        }
    }

    // Cast rays through a screen grid; every visible ground hit must be inside some selected tile.
    const double tanHalfV = std::tan(cam.verticalFov * M_PI / 360.0);
    const double tanHalfH = std::tan(cam.horizontalFov * M_PI / 360.0);
    int groundRays = 0;
    int uncovered = 0;
    std::string firstUncovered;
    for (int iy = 0; iy <= 20; ++iy) {
        for (int ix = 0; ix <= 20; ++ix) {
            const double ndcX = ix / 10.0 - 1.0;
            const double ndcY = iy / 10.0 - 1.0;
            const Vec3D dir = Vec3DHelper::normalize(cam.forward + cam.right * (ndcX * tanHalfH) + cam.up * (ndcY * tanHalfV));
            const double cd = cam.cameraWorld.x * dir.x + cam.cameraWorld.y * dir.y + cam.cameraWorld.z * dir.z;
            const double cc = cam.cameraWorld.x * cam.cameraWorld.x + cam.cameraWorld.y * cam.cameraWorld.y +
                              cam.cameraWorld.z * cam.cameraWorld.z;
            const double disc = cd * cd - (cc - 1.0);
            if (disc < 0.0) {
                continue; // sky
            }
            const double t = -cd - std::sqrt(disc);
            if (t <= 0.0) {
                continue;
            }
            const Vec3D hit = cam.cameraWorld + dir * t;
            const auto hit4326 = unitSphereCartesianToWgs84SurfaceForTest(hit);
            const auto hit3857 = helper->convert(CoordinateSystemIdentifiers::EPSG3857(), hit4326);
            groundRays++;

            bool covered = false;
            for (const auto &rect : tileRects) {
                if (hit3857.x >= rect[0] && hit3857.x <= rect[1] && hit3857.y >= rect[2] && hit3857.y <= rect[3]) {
                    covered = true;
                    break;
                }
            }
            if (!covered) {
                uncovered++;
                if (firstUncovered.empty()) {
                    const double distMeters = t * 6378137.0;
                    firstUncovered = "ndc(" + std::to_string(ndcX) + "," + std::to_string(ndcY) + ") dist " +
                                     std::to_string(distMeters / 1000.0) + "km";
                }
            }
        }
    }
    CAPTURE(groundRays, uncovered, firstUncovered);
    REQUIRE(groundRays > 0);
    CHECK(uncovered == 0);
}


TEST_CASE("A 3d source stops refining where nothing deeper exists, instead of leaving a hole") {
    // Mapterhorn over Brixen is this shape: the elevation stops at z15 while the camera keeps
    // zooming. Refining into a quad whose four children are all absent used to emit nothing at all
    // for that ground - the children were dropped, and the parent fallback layers are derived from
    // the tiles that do get emitted, so the parent never appeared either. The result was a hole.
    constexpr int availableTo = 3;

    const auto cam = makeOrbitCamera(/*longitude*/ 8.0, /*latitude*/ 47.0, /*cameraDistance*/ 1.02, /*fovyDeg*/ 42.0,
                                     /*aspect*/ 1.0);
    auto select = [&](bool withAvailability) {
        auto scheduler = std::make_shared<TestScheduler>();
        std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
        // maskTile mirrors Tiled2dMapRasterLayer, which is what makes the selector build the
        // parent fallback layers that the coverage depends on.
        auto source = makeTerrainGlobeSource(scheduler, loaders, /*maskTile*/ true);
        if (withAvailability) {
            source->setTileAvailabilityProvider(
                [](const Tiled2dMapTileInfo &tile) -> std::optional<bool> { return tile.zoomIdentifier <= availableTo; });
        }
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               /*width*/ 1000.0f, /*height*/ 1000.0f, /*focusPointAltitude*/ 0.0f,
                               Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), /*zoom*/ 100000.0,
                               cam.cameraPosition, MapCamera3dMode::ORBIT);
        return source;
    };

    // Ground each selection covers, named by the tile that owns it at the deepest level the
    // restricted source actually has.
    auto groundAtAvailableLevel = [](const std::shared_ptr<TerrainGlobeTestSource> &source, bool leavesOnly) {
        std::set<std::pair<int, int>> ground;
        for (const auto &layer : source->capturedLayers) {
            if (leavesOnly && layer.targetZoomLevelOffset != 0) {
                continue;
            }
            for (const auto &tile : layer.visibleTiles) {
                const int z = tile.tileInfo.zoomIdentifier;
                if (z < availableTo) {
                    continue; // spans more than one cell; the deeper entries account for it
                }
                ground.insert({tile.tileInfo.x >> (z - availableTo), tile.tileInfo.y >> (z - availableTo)});
            }
        }
        return ground;
    };

    auto restricted = select(true);
    const auto required = groundAtAvailableLevel(select(false), /*leavesOnly*/ true);
    const auto covered = groundAtAvailableLevel(restricted, /*leavesOnly*/ false);

    REQUIRE(!required.empty());
    size_t uncovered = 0;
    for (const auto &cell : required) {
        if (covered.find(cell) == covered.end()) {
            uncovered++;
        }
    }
    INFO("ground cells left with no tile at all: " << uncovered);
    CHECK(uncovered == 0);

    // And nothing deeper than the source has may be selected, which is the point of checking
    // availability during selection rather than when the tiles are requested.
    int deepestSelected = -1;
    for (const auto &layer : restricted->capturedLayers) {
        for (const auto &tile : layer.visibleTiles) {
            deepestSelected = std::max(deepestSelected, tile.tileInfo.zoomIdentifier);
        }
    }
    CHECK(deepestSelected == availableTo);
}

TEST_CASE("A TAV file built for another tile scheme is refused") {
    // Same x/y/zoom mean different ground under a different scheme, so a file naming one the layer
    // does not use has to be ignored rather than believed - nothing downstream could notice.
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.maskTile = true;
    zoomInfo.numDrawPreviousLayers = 0;
    auto layerConfig = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 6));

    auto wrongScheme = TavIndexInterface::parse(::djinni::DataRef(splitWorldTav(CoordinateSystemIdentifiers::EPSG4326())));
    REQUIRE(wrongScheme != nullptr);
    CHECK(wrongScheme->crs() == CoordinateSystemIdentifiers::EPSG4326());

    auto scheduler = std::make_shared<TestScheduler>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        layerConfig, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{std::make_shared<NothingTestLoader>()});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->setTileAvailability(wrongScheme);

    auto rect = RectCoord(Coord(3857, -1000000, 6000000, 0), Coord(3857, 1000000, 5000000, 0));
    source->onVisibleBoundsChanged(rect, 0, 4371851);
    scheduler->drain();

    // The file it was handed says the east half stops at z4. Since it was refused, the east half
    // still gets its z6 tiles - the source behaves as though nothing had been attached.
    bool sawDeepEast = false;
    for (const auto &[tile, state] : source->getCurrentTileStates()) {
        if (tile.zoomIdentifier == 6 && tile.x >= 32) {
            sawDeepEast = true;
        }
    }
    CHECK(sawDeepEast);
}

TEST_CASE("External depth switches only for visible render objects", "[external-depth]") {
    struct Target final : RenderTargetInterface {
        std::shared_ptr<OpenGlRenderTargetInterface> asGlRenderTargetInterface() override { return nullptr; }
        void setCached(bool) override {}
        void invalidate() override {}
        bool needsRender() override { return true; }
        void didRender() override {}
        std::shared_ptr<TextureHolderInterface> getTexture(const Vec2I &) override { return nullptr; }
    };
    struct Graphics final : GraphicsObjectInterface {
        int draws = 0;
        bool isReady() override { return true; }
        void setup(const std::shared_ptr<RenderingContextInterface> &) override {}
        void clear() override {}
        void pause() override {}
        void resume(const std::shared_ptr<RenderingContextInterface> &) override {}
        void setIsInverseMasked(bool) override {}
        void setDebugLabel(const std::string &) override {}
        void render(const std::shared_ptr<RenderingContextInterface> &, const RenderPassConfig &, int64_t, int64_t,
                    const Vec3D &, bool, double, bool) override { ++draws; }
    };
    auto context = std::make_shared<CameraTestRenderingContext>();
    const bool supported = GENERATE(false, true);
    context->supportsExternalDepth = supported;
    auto scene = SceneInterface::create(nullptr, nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                         std::make_shared<TestScheduler>(), 62, true);
    auto graphics = std::make_shared<Graphics>();
    auto hidden = std::make_shared<RenderObject>(graphics);
    hidden->setHidden(true);
    auto visible = std::make_shared<RenderObject>(graphics);
    auto pass = std::make_shared<RenderPass>(RenderPassConfig(0, false, nullptr, 0, 0, 0, 0),
                                           std::vector<std::shared_ptr<RenderObjectInterface>>{});
    pass->setDepthTestTarget(std::make_shared<Target>());
    const auto draw = [&] {
        scene->getRenderer()->addToRenderQueue(pass);
        scene->getRenderer()->drawFrame(context, map->getCamera()->asCameraInterface(), nullptr);
    };
    draw();
    CHECK(context->depthTargetChanges == 0);
    pass->addRenderObject(hidden);
    draw();
    CHECK(context->depthTargetChanges == 0);
    pass->addRenderObject(visible);
    pass->addRenderObject(visible);
    draw();
    CHECK(context->depthTargetChanges == (supported ? 2 : 1));
    CHECK(graphics->draws == (supported ? 2 : 0));
}

TEST_CASE("Pose keeps bounded coarse coverage for turning", "[pose-surround]") {
    const bool displaced = GENERATE(false, true);
    const bool masks = GENERATE(false, true);
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto loader = std::make_shared<BlockingTestLoader>(std::unordered_map<std::string, std::string>{});
    const auto source = makeTerrainGlobeSource(scheduler, {loader}, masks, 16);
    source->setDisplacedTerrainTileSelectionEnabled(displaced);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->scheduleCapturedTiles = true;
    const auto cam = makePoseCamera(8.0, 47.0, 430, 0, 72, 1179.0 / 2556, 2000000, 460, 1179);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    const auto helper = CoordinateConversionHelperInterface::independentInstance();
    const auto levelAt = [&](double lon, double lat) {
        const auto point = helper->convert(3857, Coord(4326, lon, lat, 0));
        int level = -1;
        for (const auto &layer : source->capturedLayers) {
            if (layer.targetZoomLevelOffset != 0) continue;
            for (const auto &entry : layer.visibleTiles) {
                const auto &b = entry.tileInfo.bounds;
                if (point.x >= std::min(b.topLeft.x, b.bottomRight.x) && point.x <= std::max(b.topLeft.x, b.bottomRight.x) &&
                    point.y >= std::min(b.topLeft.y, b.bottomRight.y) && point.y <= std::max(b.topLeft.y, b.bottomRight.y))
                    level = std::max(level, entry.tileInfo.zoomIdentifier);
            }
        }
        return level;
    };
    // Freeze the north-facing selection and look around: points about 40 km away
    // must already be covered at low detail, not just by unloaded ancestor entries.
    for (const auto &[lon, lat] : std::vector<std::pair<double, double>>{{8, 46.64}, {7.48, 47}, {8.52, 47}}) {
        const int level = levelAt(lon, lat);
        CAPTURE(displaced, masks, lon, lat, level);
        CHECK(level >= 0);
        CHECK(level <= 12);
    }
    size_t leaves = 0;
    for (const auto &layer : source->capturedLayers)
        if (layer.targetZoomLevelOffset == 0) leaves += layer.visibleTiles.size();
    CAPTURE(displaced, masks, leaves);
    CHECK(leaves < 1000);
    CHECK(source->numLoadingOrQueued() >= leaves);
    CHECK(source->numLoadingOrQueued() < 1500);
    source->onVisibleTilesChangedForTest({}, false);
}

TEST_CASE("Pose fallback pyramid excludes virtual levels", "[pose-surround]") {
    const bool displaced = GENERATE(false, true);
    const auto scheduler = std::make_shared<TestScheduler>();
    auto source = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, true, 11, 8);
    source->setDisplacedTerrainTileSelectionEnabled(displaced);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const auto cam = makePoseCamera(7.7491, 46.0207, 2020, 227, 60, 1179.0 / 2556, 2000000, 460, 1179);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    REQUIRE_FALSE(source->capturedLayers.empty());
    bool hasMinimum = false;
    for (const auto &layer : source->capturedLayers) {
        for (const auto &tile : layer.visibleTiles) {
            CHECK(tile.tileInfo.zoomIdentifier >= 8);
            CHECK(tile.tileInfo.zoomIdentifier <= 11);
            hasMinimum |= tile.tileInfo.zoomIdentifier == 8;
        }
    }
    CHECK(hasMinimum);
}

TEST_CASE("Pose keeps off-screen near-camera terrain coarse", "[pose-surround]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto source = makeTerrainGlobeSource(
        scheduler, {std::make_shared<NothingTestLoader>()}, false, 18);
    const auto cam = makePoseCamera(8.0, 47.0, 4000, 3, 72, 1179.0 / 2556, 2000000, 460, 1179);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);

    const auto helper = CoordinateConversionHelperInterface::independentInstance();
    const auto point = helper->convert(3857, Coord(4326, 8.0065, 47.0, 0));
    int levelNearCamera = -1;
    for (const auto &layer : source->capturedLayers) {
        if (layer.targetZoomLevelOffset != 0) continue;
        for (const auto &entry : layer.visibleTiles) {
            const auto &bounds = entry.tileInfo.bounds;
            if (point.x >= std::min(bounds.topLeft.x, bounds.bottomRight.x) &&
                point.x <= std::max(bounds.topLeft.x, bounds.bottomRight.x) &&
                point.y >= std::min(bounds.topLeft.y, bounds.bottomRight.y) &&
                point.y <= std::max(bounds.topLeft.y, bounds.bottomRight.y)) {
                levelNearCamera = std::max(levelNearCamera, entry.tileInfo.zoomIdentifier);
            }
        }
    }

    // The point is about 500 m to the right of the north-facing camera and inside its near-camera radius.
    // It remains detailed enough for turns (imagery at 1.3 texels per pixel), but does not inherit the
    // viewport's maximum level.
    REQUIRE(levelNearCamera >= 0);
    CHECK(levelNearCamera >= 14);
    CHECK(levelNearCamera <= 17);
}

namespace {

class CountingTileLoader final : public NothingTestLoader {
  public:
    std::vector<std::string> requests;
    djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url,
                                                  const std::optional<std::string> &etag) override {
        requests.push_back(url);
        return NothingTestLoader::loadDataAsync(url, etag);
    }
};

static std::unordered_set<Tiled2dMapTileInfo> selectedLeaves(const GlobeTestSource &source) {
    std::unordered_set<Tiled2dMapTileInfo> leaves;
    for (const auto &layer : source.capturedLayers) {
        if (layer.targetZoomLevelOffset != 0) continue;
        for (const auto &entry : layer.visibleTiles) leaves.insert(entry.tileInfo);
    }
    return leaves;
}

static int selectedLevelAt(const GlobeTestSource &source, const Coord &wgs84) {
    const auto point = CoordinateConversionHelperInterface::independentInstance()->convert(3857, wgs84);
    int level = -1;
    for (const auto &tile : selectedLeaves(source)) {
        if (coordsutil::checkRectContainsCoord(tile.bounds, point)) level = std::max(level, tile.zoomIdentifier);
    }
    return level;
}

// Sample actual viewport rays rather than assuming that a small tile count proves coverage.
struct SampledGroundCoverage {
    int groundRays, uncovered, foregroundLevel;
};

static SampledGroundCoverage sampledGroundCoverage(const TestCameraMatrices &cam,
                                                   const std::unordered_set<Tiled2dMapTileInfo> &tiles,
                                                   double terrainHeight) {
    std::vector<double> view(cam.viewMatrix.begin(), cam.viewMatrix.end());
    std::vector<double> projection(cam.projectionMatrix.begin(), cam.projectionMatrix.end());
    std::vector<double> vp(16), inverse(16);
    MatrixD::multiplyMM(vp, 0, projection, 0, view, 0);
    REQUIRE(MatrixD::invertM(inverse, 0, vp, 0));
    const auto eye = cam.cameraPosition + cam.origin;
    const double radius = 1.0 + terrainHeight / 6378137.0;
    const auto helper = CoordinateConversionHelperInterface::independentInstance();
    int groundRays = 0, uncovered = 0;
    int foregroundLevel = -1;
    double nearestDistance = std::numeric_limits<double>::infinity();
    for (int iy = 0; iy <= 8; ++iy) {
        for (int ix = 0; ix <= 8; ++ix) {
            const double x = ix / 4.0 - 1.0, y = iy / 4.0 - 1.0;
            const auto nearPoint = MatrixD::multiply(inverse, Vec4D(x, y, -1, 1));
            // An interior clip depth stays finite even when the projection's far plane is infinite.
            const auto farPoint = MatrixD::multiply(inverse, Vec4D(x, y, 0.5, 1));
            const auto direction = Vec3DHelper::normalize(Vec3D(farPoint.x / farPoint.w - nearPoint.x / nearPoint.w,
                                                               farPoint.y / farPoint.w - nearPoint.y / nearPoint.w,
                                                               farPoint.z / farPoint.w - nearPoint.z / nearPoint.w));
            const double dot = Vec3DHelper::dotProduct(eye, direction);
            const double discriminant = dot * dot - (Vec3DHelper::dotProduct(eye, eye) - radius * radius);
            if (discriminant < 0) continue; // Sky.
            const double distance = -dot - std::sqrt(discriminant);
            if (distance <= 0) continue;
            ++groundRays;
            const auto hit = helper->convert(3857, unitSphereCartesianToWgs84SurfaceForTest(eye + direction * distance));
            const bool covered = std::any_of(tiles.begin(), tiles.end(), [&](const auto &tile) {
                return coordsutil::checkRectContainsCoord(tile.bounds, hit);
            });
            uncovered += !covered;
            if (distance < nearestDistance) {
                nearestDistance = distance;
                foregroundLevel = -1;
                for (const auto &tile : tiles) {
                    if (coordsutil::checkRectContainsCoord(tile.bounds, hit)) {
                        foregroundLevel = std::max(foregroundLevel, tile.zoomIdentifier);
                    }
                }
            }
        }
    }
    return {groundRays, uncovered, foregroundLevel};
}

} // namespace

TEST_CASE("Displaced pose detail does not depend on the source maximum zoom", "[tile-demand][pose]") {
    // A coarse DEM pyramid must clamp the requested detail after perspective penalties, not before.
    // The camera's coarse parent has its center behind the eye, despite containing visible foreground.
    const auto cam = makePoseCamera(11.814646, 46.666971, 2081, 16.856, 70.708, 804.0 / 1624,
                                    2000000, 62, 804, 149.753);
    const auto foreground = unitSphereCartesianToWgs84SurfaceForTest(cam.cameraWorld + cam.forward * (3000.0 / 6378137.0));
    const auto select = [&](int maxZoom) {
        const auto source = makeTerrainGlobeSource(std::make_shared<TestScheduler>(),
                                                  {std::make_shared<NothingTestLoader>()}, false, maxZoom, 8);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               804, 1624, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
        CHECK(selectedLeaves(*source).size() <= 512);
        return source;
    };
    const auto deepSource = select(20);
    const auto shallowSource = select(11);
    REQUIRE(selectedLevelAt(*deepSource, foreground) >= 11);
    CHECK(selectedLevelAt(*shallowSource, foreground) == 11);
}

TEST_CASE("Terrain pose detail follows the eye's clearance above the terrain", "[tile-demand][pose]") {
    // An AR or VR eye 2 m above a valley floor at 800 m, looking 5 degrees down.
    const auto cam = makePoseCamera(8, 47, 802, 5, 60, 1206.0 / 2622, 2000000, 460, 1206);
    const auto ahead = [&](double meters) {
        return unitSphereCartesianToWgs84SurfaceForTest(cam.cameraWorld + cam.forward * (meters / 6378137.0));
    };
    // MapCamera3d::getPoseDerivedZoom: the viewport width at twice the 2 m ground clearance.
    const double poseZoom = 2.0 * std::tan(cam.horizontalFov * M_PI / 360.0) * 4.0 * (460 / 0.0254) / 1206;
    const auto select = [&](float terrainUnderEye) {
        const auto source = makeTerrainGlobeSource(std::make_shared<TestScheduler>(),
                                                  {std::make_shared<NothingTestLoader>()}, false, 20);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1206, 2622, terrainUnderEye, cam.focus, poseZoom, cam.cameraPosition, MapCamera3dMode::POSE);
        return source;
    };
    const auto onGround = select(800);
    const auto overSeaLevel = select(0);
    const int nearGround = selectedLevelAt(*onGround, ahead(150));
    const int nearSeaLevel = selectedLevelAt(*overSeaLevel, ahead(150));
    const int far = selectedLevelAt(*onGround, ahead(5000));
    CAPTURE(nearGround, nearSeaLevel, far, selectedLeaves(*onGround).size());
    // 150 m from a 2 m eye is over five times closer than from 802 m.
    CHECK(nearGround >= nearSeaLevel + 2);
    // 5 km away a pixel spans about 2.3 m, so a 512 pixel z15 tile (0.8 km) already gives 1.4 texels per pixel.
    CHECK(far <= 16);
    // Each level adds a ring of about 50 tiles; a z20 source reaches z20 within tens of meters.
    CHECK(selectedLeaves(*onGround).size() <= 1024);
}

TEST_CASE("Terrain orbit and pose select the same detail for the same view", "[tile-demand][orbit]") {
    // An eye 300 m above terrain at 800 m, looking 10 degrees down along a valley. Orbit used to derive
    // its detail from the map zoom and the terrain height at its focus, and loaded the foreground coarser.
    const auto cam = makePoseCamera(8, 47, 1100, 10, 60, 1206.0 / 2622, 2000000, 460, 1206);
    const auto ahead = [&](double meters) {
        return unitSphereCartesianToWgs84SurfaceForTest(cam.cameraWorld + cam.forward * (meters / 6378137.0));
    };
    const auto select = [&](MapCamera3dMode mode, float zoom) {
        const auto source = makeTerrainGlobeSource(std::make_shared<TestScheduler>(),
                                                  {std::make_shared<NothingTestLoader>()}, false, 20);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1206, 2622, 800, cam.focus, zoom, cam.cameraPosition, mode);
        return source;
    };
    const auto pose = select(MapCamera3dMode::POSE, cam.zoom);
    // The orbit zoom no longer matters for displaced terrain.
    const auto orbit = select(MapCamera3dMode::ORBIT, 4.0f * cam.zoom);
    for (const double meters : {1000.0, 3000.0, 10000.0}) {
        const int poseLevel = selectedLevelAt(*pose, ahead(meters));
        const int orbitLevel = selectedLevelAt(*orbit, ahead(meters));
        CAPTURE(meters, poseLevel, orbitLevel);
        REQUIRE(poseLevel >= 0);
        CHECK(orbitLevel == poseLevel);
    }
}

TEST_CASE("Terrain pose coarsens ground compressed beyond the texel compression limit", "[tile-demand][pose]") {
    // An AR or VR eye 2 m above a valley floor at 800 m, looking 5 degrees down.
    const auto cam = makePoseCamera(8, 47, 802, 5, 60, 1206.0 / 2622, 2000000, 460, 1206);
    const auto ahead = [&](double meters) {
        return unitSphereCartesianToWgs84SurfaceForTest(cam.cameraWorld + cam.forward * (meters / 6378137.0));
    };
    const double poseZoom = 2.0 * std::tan(cam.horizontalFov * M_PI / 360.0) * 4.0 * (460 / 0.0254) / 1206;
    const auto source = makeTerrainGlobeSource(std::make_shared<TestScheduler>(),
                                              {std::make_shared<NothingTestLoader>()}, false, 20);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           1206, 2622, 800, cam.focus, poseZoom, cam.cameraPosition, MapCamera3dMode::POSE);
    const int near = selectedLevelAt(*source, ahead(8));
    const int far = selectedLevelAt(*source, ahead(1000));
    CAPTURE(near, far, selectedLeaves(*source).size());
    // 8 m ahead of a 2 m eye the ground is compressed about four times, far below the limit.
    CHECK(near >= 19);
    // 1 km ahead it is compressed about 500 times, eight times the limit. A large tile is judged
    // at its point closest to the eye, so it coarsens less than that. Without the limit this view
    // selects z17 there and about 360 tiles in total.
    CHECK(far <= 16);
    CHECK(selectedLeaves(*source).size() <= 200);
}

TEST_CASE("Representative views load bounded unique tile sets with visible ground coverage", "[tile-demand]") {
    struct View {
        const char *name;
        MapCamera3dMode mode;
        bool displaced;
        double altitudeOrZoom;
        float pitch;
        double terrainHeight;
        size_t maxLeaves, maxLoaded;
        int minForegroundLevel;
    };
    // Per-source demand budgets for a 1179x2556 viewport and a full z0..z20 pyramid.
    // Allow LOD boundary variation, but reject thousands of off-screen detail tiles.
    // At 47 degrees latitude, z17 is about 210 m wide: a conservative foreground floor for the
    // 430 m street view. From 4 km, the nearest visible ground is more than 6 km away, where a
    // screen pixel spans over 3.5 m; a 512 pixel z14 tile (1.7 km) still gives one texel per pixel.
    const std::array<View, 7> views{{
        {"street-level flat pose", MapCamera3dMode::POSE, false, 430, 0, 0, 512, 768, 17},
        {"downward flat pose", MapCamera3dMode::POSE, false, 430, 45, 0, 512, 768, 18},
        {"terrain pose near horizon", MapCamera3dMode::POSE, true, 4000, 3, 0, 512, 768, 14},
        {"close mountain orbit", MapCamera3dMode::ORBIT, true, 1000, 75, 1650, 512, 768, 18},
        {"regional orbit", MapCamera3dMode::ORBIT, true, 60000, 70, 0, 512, 768, 11},
        {"global orbit", MapCamera3dMode::ORBIT, true, 20000000, 25, 0, 256, 512, 3},
        {"close sea-level orbit", MapCamera3dMode::ORBIT, true, 1000, 75, 0, 512, 768, 18},
    }};
    const int index = GENERATE(0, 1, 2, 3, 4, 5, 6);
    const auto &view = views[index];
    const bool masks = GENERATE(false, true);
    CAPTURE(view.name, masks);
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto loader = std::make_shared<CountingTileLoader>();
    const auto source = makeTerrainGlobeSource(scheduler, {loader}, masks, 20);
    source->setDisplacedTerrainTileSelectionEnabled(view.displaced);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->scheduleCapturedTiles = true;
    TestCameraMatrices cam;
    Coord focus(4326, 8.0, 47.0, 0);
    double zoom = view.altitudeOrZoom;
    if (view.mode == MapCamera3dMode::POSE) {
        const auto pose = makePoseCamera(8, 47, view.altitudeOrZoom, view.pitch, 72, 1179.0 / 2556, 2000000, 460, 1179);
        cam.viewMatrix = pose.viewMatrix;
        cam.projectionMatrix = pose.projectionMatrix;
        cam.origin = pose.origin;
        cam.cameraPosition = pose.cameraPosition;
        cam.verticalFov = pose.verticalFov;
        cam.horizontalFov = pose.horizontalFov;
        focus = pose.focus;
        zoom = pose.zoom;
    } else {
        cam = makeProductionOrbitCamera(focus, zoom, view.pitch, 0, -0.01f, view.terrainHeight);
    }
    const auto select = [&] {
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1179, 2556, cam.focusAltitude, focus, zoom, cam.cameraPosition, view.mode);
    };
    select();
    const auto leaves = selectedLeaves(*source);
    std::unordered_set<Tiled2dMapTileInfo> expected;
    for (const auto &layer : source->capturedLayers) {
        // A terrain pose loads only its leaves, a flat pose one parent fallback too; an orbit keeps
        // all ancestors.
        const int deepestOffset = view.displaced ? 0 : -1;
        if (view.mode == MapCamera3dMode::POSE && layer.targetZoomLevelOffset < deepestOffset) continue;
        for (const auto &entry : layer.visibleTiles) expected.insert(entry.tileInfo);
    }
    const size_t demand = expected.size();
    CAPTURE(leaves.size(), demand);
    CHECK(source->numLoadingOrQueued() == demand);
    REQUIRE(!leaves.empty());
    CHECK(leaves.size() <= view.maxLeaves);
    CHECK(demand >= leaves.size());
    CHECK(demand <= view.maxLoaded);

    scheduler->drain();
    const auto loaded = source->getCurrentTiles();
    CHECK(source->numLoadingOrQueued() == 0);
    for (const auto &[loaderIndex, errors] : source->getErrorTiles()) CHECK(errors.empty());
    CHECK(loaded == expected);
    CHECK(loader->requests.size() == demand);
    CHECK(std::set<std::string>(loader->requests.begin(), loader->requests.end()).size() == demand);
    for (const auto &tile : leaves) CHECK(loaded.count(tile) == 1);
    const auto [groundRays, uncovered, foregroundLevel] = sampledGroundCoverage(cam, leaves, view.terrainHeight);
    CAPTURE(groundRays, uncovered, foregroundLevel);
    REQUIRE(groundRays > 0);
    CHECK(uncovered == 0);
    // The nearest visible ground must retain detail. The eye's footprint may be behind the view.
    CHECK(foregroundLevel >= view.minForegroundLevel);

    // A stationary camera must neither grow demand nor download the same tiles again.
    select();
    scheduler->drain();
    CHECK(source->getCurrentTiles() == loaded);
    CHECK(loader->requests.size() == demand);
    CHECK(source->numLoadingOrQueued() == 0);
}

TEST_CASE("Pose turning buffer loses detail with distance while keeping nearby coverage", "[tile-demand][pose-surround]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto source = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, false, 20);
    const auto cam = makePoseCamera(8, 47, 4000, 3, 72, 1179.0 / 2556, 2000000, 460, 1179);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    // Sideways points are outside the north-facing viewport but inside its turning buffer.
    const int nearLevel = selectedLevelAt(*source, Coord(4326, 8.0065, 47, 0)); // ~500 m
    const int middleLevel = selectedLevelAt(*source, Coord(4326, 8.04, 47, 0)); // ~3 km
    const int farLevel = selectedLevelAt(*source, Coord(4326, 8.075, 47, 0)); // ~5.7 km
    CAPTURE(nearLevel, middleLevel, farLevel);
    // Off-screen terrain is far coarser than on screen, so ground near the viewport keeps the level of
    // the on-screen parent it is reached through and the detail falls only further out.
    REQUIRE(nearLevel >= 14);
    REQUIRE(farLevel >= 0);
    CHECK(nearLevel <= 17);
    CHECK(middleLevel <= nearLevel);
    CHECK(farLevel < nearLevel);
}

TEST_CASE("Pose selection tolerates jitter but accumulates movement", "[pose-selection-tolerance]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto source = makeTerrainGlobeSource(scheduler, {std::make_shared<NothingTestLoader>()}, true, 12);
    source->setDisplacedTerrainTileSelectionEnabled(GENERATE(false, true));
    const auto select = [&](double heading, double longitudeOffset = 0, float width = 1179, float fov = 72) {
        auto cam = makePoseCamera(8.5436869 + longitudeOffset, 47.3756371, 430, 5, fov, width / 2556.0,
                                 2000000, 460, width, heading);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               width, 2556, 428, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
        return source->cameraSelectionHashForTest();
    };
    const auto initial = select(0);
    for (double yaw : {0.01, -0.01, 0.05, -0.05, 0.1, 0.2}) CHECK(select(yaw) == initial);
    const auto turned = select(0.3);
    CHECK(turned != initial);
    // Each step is small, but movement is measured from the last selection.
    for (double offset : {1e-6, 2e-6, 3e-6, 4e-6, 5e-6}) CHECK(select(0.3, offset) == turned);
    const auto moved = select(0.3, 1e-5);
    CHECK(moved != turned);
    CHECK(select(0.3, 1e-5, 1200) != moved);
    const auto resized = select(0.3, 1e-5, 1200);
    CHECK(select(0.3, 1e-5, 1200, 80) != resized);
    const auto beforePause = select(0.3, 1e-5, 1200, 80);
    source->setTileLoadingPaused(true);
    source->setTileLoadingPaused(false);
    // Even a below-threshold update must be processed after resume.
    CHECK(select(0.31, 1e-5, 1200, 80) != beforePause);
}

namespace {
class DecodeBenchmarkTexture final : public TextureHolderInterface {
  public:
    explicit DecodeBenchmarkTexture(int size = 512) : pixels(makePixels(size)), size(size) {}
    int32_t getImageWidth() override { return size; }
    int32_t getImageHeight() override { return size; }
    int32_t getTextureWidth() override { return size; }
    int32_t getTextureHeight() override { return size; }
    int32_t attachToGraphics() override { return 0; }
    void clearFromGraphics() override {}
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getTextureRgbaBytes() override { return pixels; }
    djinni::DataRef pixels;
  private:
    int size;
    static std::vector<uint8_t> makePixels(int size) {
        std::vector<uint8_t> bytes(size * size * 4);
        for (size_t i = 0; i < bytes.size() / 4; ++i) {
            bytes[i * 4] = uint8_t(i);
            bytes[i * 4 + 1] = uint8_t(i >> 8);
            bytes[i * 4 + 2] = uint8_t(i * 73);
            bytes[i * 4 + 3] = uint8_t(i * 17);
        }
        return bytes;
    }
};
// Previous eager implementation, retained only as the benchmark/reference baseline.
std::shared_ptr<CpuElevationGrid> decodeFloatGrid(const std::shared_ptr<TextureHolderInterface> &texture,
                                                const Vec3D &factors, double shift) {
    const auto bytes = texture->getTextureRgbaBytes();
    const int width = texture->getTextureWidth();
    const int height = texture->getTextureHeight();
    std::vector<float> elevations(static_cast<size_t>(width) * static_cast<size_t>(height));
    const auto *data = bytes.buf();
    const double red = factors.x / 255.0;
    const double green = factors.y / 255.0;
    const double blue = factors.z / 255.0;
    for (size_t i = 0; i < elevations.size(); ++i) {
        elevations[i] = static_cast<float>(data[i * 4] * red + data[i * 4 + 1] * green + data[i * 4 + 2] * blue - shift);
    }
    return std::make_shared<CpuElevationGrid>(std::move(elevations), width, height);
}

// One synthetic line-of-sight profile across a tile; no cached query results.
double sampleProfile(const CpuElevationGrid &grid) {
    double sum = 0;
    for (int i = 0; i < 8192; ++i) {
        const double t = i / 8191.0;
        sum += grid.sample(t, 0.1 + 0.8 * t);
    }
    return sum;
}

}

TEST_CASE("CPU elevation decoding preserves normalized RGB arithmetic", "[elevation-decode]") {
    const int size = GENERATE(1, 3, 5, 512);
    auto texture = std::make_shared<DecodeBenchmarkTexture>(size);
    const auto encoding = GENERATE(RasterDemEncoding::TERRARIUM, RasterDemEncoding::MAPBOX);
    Tiled2dMapElevationProvider provider(CoordinateConversionHelperInterface::independentInstance(), 1.0, encoding);
    const auto factors = provider.decodeFactors();
    const double shift = provider.decodeShift();
    const auto grid = Tiled2dMapElevationProvider::decodeGrid(texture, factors, shift);
    REQUIRE(grid);
    REQUIRE(grid->valid());
    REQUIRE(grid->elevations.empty());
    const auto bytes = texture->pixels.buf();
    const double red = factors.x / 255.0;
    const double green = factors.y / 255.0;
    const double blue = factors.z / 255.0;
    bool identical = true;
    for (size_t i = 0; i < static_cast<size_t>(size * size); ++i) {
        const float expected = static_cast<float>(bytes[i * 4] * red + bytes[i * 4 + 1] * green + bytes[i * 4 + 2] * blue - shift);
        identical &= grid->elevationAt(i) == expected;
    }
    CHECK(identical);
    const auto eager = decodeFloatGrid(texture, factors, shift);
    texture.reset(); // The grid must own its pixels independently of the texture holder.
    const auto copy = *grid;
    bool sameSamples = true;
    for (double u : {-0.1, 0.0, 0.25, 0.5, 0.99, 1.0, 1.1}) {
        for (double v : {-0.1, 0.0, 0.33, 0.5, 0.9, 1.0, 1.1}) {
            sameSamples &= copy.sample(u, v) == eager->sample(u, v);
        }
    }
    CHECK(sameSamples);
}

TEST_CASE("CPU elevation decode benchmark", "[!benchmark][elevation-decode-benchmark]") {
    auto texture = std::make_shared<DecodeBenchmarkTexture>();
    Tiled2dMapElevationProvider provider(CoordinateConversionHelperInterface::independentInstance(), 1.0,
                                        RasterDemEncoding::TERRARIUM);
    const auto factors = provider.decodeFactors();
    const auto shift = provider.decodeShift();
    // Both paths begin with retained RGBA. Image decoding and GPU readback are excluded.
    BENCHMARK("512x512 prepare: eager float grid") {
        return decodeFloatGrid(texture, factors, shift);
    };
    BENCHMARK("512x512 prepare: on-demand RGBA") {
        return Tiled2dMapElevationProvider::decodeGrid(texture, factors, shift);
    };
    const auto eager = decodeFloatGrid(texture, factors, shift);
    const auto lazy = Tiled2dMapElevationProvider::decodeGrid(texture, factors, shift);
    BENCHMARK("8192 bilinear samples: eager float grid") {
        return sampleProfile(*eager);
    };
    BENCHMARK("8192 bilinear samples: on-demand RGBA") {
        return sampleProfile(*lazy);
    };
    BENCHMARK("512x512 prepare + 8192 samples: eager") {
        return sampleProfile(*decodeFloatGrid(texture, factors, shift));
    };
    BENCHMARK("512x512 prepare + 8192 samples: on-demand") {
        return sampleProfile(*Tiled2dMapElevationProvider::decodeGrid(texture, factors, shift));
    };
}

TEST_CASE("Flat pose loads detail and immediate fallback without all ancestors") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto loader = std::make_shared<BlockingTestLoader>(std::unordered_map<std::string, std::string>{});
    const int previousLayers = GENERATE(0, 3);
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.adaptScaleToScreen = false;
    zoomInfo.numDrawPreviousLayers = previousLayers;
    zoomInfo.maskTile = true;
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "mock", "test-data://tile/{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 16));
    auto conversion = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    auto source = std::make_shared<TerrainGlobeTestSource>(
        MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), conversion, config, scheduler,
        std::vector<std::shared_ptr<LoaderInterface>>{loader});
    source->setDisplacedTerrainTileSelectionEnabled(false);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->scheduleCapturedTiles = true;
    const auto cam = makePoseCamera(8.5436869, 47.3756371, 430, 0, 72, 1179.0 / 2556, 2000000, 460, 1179);
    source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                           1179, 2556, 428, Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.5436869, 47.3756371, 0),
                           cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    std::unordered_set<Tiled2dMapTileInfo> needed, all;
    for (const auto &layer : source->capturedLayers) {
        for (const auto &tile : layer.visibleTiles) {
            all.insert(tile.tileInfo);
            if (layer.targetZoomLevelOffset >= -std::max(1, previousLayers)) {
                needed.insert(tile.tileInfo);
            }
        }
    }
    REQUIRE(source->capturedLayers.size() > 1);
    const auto &leaves = source->capturedLayers.front().visibleTiles;
    const auto first = std::min_element(leaves.begin(), leaves.end(), [](const auto &a, const auto &b) {
        return a.priority < b.priority;
    });
    REQUIRE(first != leaves.end());
    bool parentLoadsFirst = false;
    for (const auto &parent : source->capturedLayers[1].visibleTiles) {
        if (parent.tileInfo.zoomIdentifier == first->tileInfo.zoomIdentifier - 1 &&
            parent.tileInfo.x == first->tileInfo.x / 2 && parent.tileInfo.y == first->tileInfo.y / 2) {
            parentLoadsFirst = parent.priority < first->priority;
        }
    }
    CHECK(parentLoadsFirst);
    REQUIRE(!needed.empty());
    REQUIRE(needed.size() < all.size());
    CHECK(source->numLoadingOrQueued() == needed.size());

    source->onVisibleTilesChangedForTest({}, false);
    CHECK(source->numLoadingOrQueued() == 0);
}

TEST_CASE("Displaced terrain requests immediate fallback before detail in orbit and pose") {
    auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    const auto mode = GENERATE(MapCamera3dMode::ORBIT, MapCamera3dMode::POSE);
    auto source = makeTerrainGlobeSource(scheduler, loaders, true, 12);
    const Coord focus(CoordinateSystemIdentifiers::EPSG4326(), 8.54, 47.38, 0.0);
    if (mode == MapCamera3dMode::ORBIT) {
        const auto cam = makeProductionOrbitCamera(focus, 60000.0, 70.0f, 20.0f);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1179, 2556, 0, focus, 60000.0f, cam.cameraPosition, mode);
    } else {
        const auto cam = makePoseCamera(8.54, 47.38, 430, 40, 72, 1179.0 / 2556, 2000000, 460, 1179);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, mode);
    }

    REQUIRE(source->capturedLayers.size() >= 3);
    const auto &detail = source->capturedLayers[0].visibleTiles;
    const auto &fallback = source->capturedLayers[1].visibleTiles;
    const auto &older = source->capturedLayers[2].visibleTiles;
    REQUIRE(!detail.empty());
    REQUIRE(!fallback.empty());
    REQUIRE(!older.empty());

    const auto firstDetail = std::min_element(detail.begin(), detail.end(), [](const auto &a, const auto &b) {
        return a.priority < b.priority;
    });
    const auto firstFallback = std::min_element(fallback.begin(), fallback.end(), [](const auto &a, const auto &b) {
        return a.priority < b.priority;
    });
    const auto firstOlder = std::min_element(older.begin(), older.end(), [](const auto &a, const auto &b) {
        return a.priority < b.priority;
    });
    CHECK(firstFallback->priority < firstDetail->priority);
    CHECK(firstDetail->priority < firstOlder->priority);
}


TEST_CASE("Flat pose projection jitter does not republish unchanged demand", "[flat-pose]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    const bool masks = GENERATE(false, true);
    const auto source = makeTerrainGlobeSource(scheduler, loaders, masks, 12);
    source->setDisplacedTerrainTileSelectionEnabled(false);
    const auto select = [&](double fov, double heading) {
        const auto cam = makePoseCamera(8.5005916, 47.3824104, 430, 5, fov, 1206.0 / 2622.0,
                                        2000000, 460, 1206, heading);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1206, 2622, 400, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    };
    select(71.2, 50);
    REQUIRE(source->capturedTileCount() > 0);
    source->capturedLayers.clear();
    // Enough FOV change to invalidate the camera-input hash, but no tile or mask change.
    select(71.22, 50);
    CHECK(source->capturedLayers.empty());
    // A meaningful turn must still publish new demand immediately, without a timer.
    select(71.22, 170);
    CHECK(source->capturedTileCount() > 0);
}

TEST_CASE("Pose selection agrees for finite and infinite far planes", "[pose-far-plane]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
    const bool displaced = GENERATE(false, true);
    const double pitch = GENERATE(5.0, 30.0, 80.0);
    CAPTURE(displaced, pitch);
    auto cam = makePoseCamera(8.5, 47.38, 430, pitch, 72, 1179.0 / 2556, 2e9, 460, 1179);
    const auto select = [&](float depthScale) {
        const auto source = makeTerrainGlobeSource(scheduler, loaders, true, 12);
        source->setDisplacedTerrainTileSelectionEnabled(displaced);
        cam.projectionMatrix[10] = depthScale;
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov,
                               1179, 2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
        std::set<std::tuple<int, int, int>> leaves;
        for (const auto &layer : source->capturedLayers) {
            if (layer.targetZoomLevelOffset != 0) continue;
            for (const auto &tile : layer.visibleTiles)
                leaves.emplace(tile.tileInfo.x, tile.tileInfo.y, tile.tileInfo.zoomIdentifier);
        }
        return leaves;
    };
    // Closest representable finite far plane versus AR's rounded infinite projection.
    const auto finite = select(std::nextafter(-1.0f, -2.0f));
    REQUIRE(!finite.empty());
    CHECK(select(-1.0f) == finite);
}

TEST_CASE("AR terrain selection does not reconstruct depth planes from rounded calibration", "[camera-depth]") {
    const auto cam = makePoseCamera(8.0447, 46.5326, 4000.0, 3.0, 72.0, 1179.0 / 2556.0, 2000000.0, 62.0, 1179.0);
    auto select = [&](bool roundedDepth) {
        auto scheduler = std::make_shared<TestScheduler>();
        std::vector<std::shared_ptr<LoaderInterface>> loaders{std::make_shared<NothingTestLoader>()};
        auto source = makeTerrainGlobeSource(scheduler, loaders, false, 16);
        auto projection = cam.projectionMatrix;
        if (roundedDepth) {
            // The actual former ARKit projection at near=0.1m, far=2,000,000m.
            projection[10] = -1.0f;
            projection[14] = -0.1f / 6378137.0f;
        }
        source->onCameraChange(cam.viewMatrix, projection, cam.origin, cam.verticalFov, cam.horizontalFov, 1179, 2556, cam.focus.z,
                               cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
        std::set<std::tuple<int, int, int>> tiles;
        for (const auto &layer : source->capturedLayers) {
            if (layer.targetZoomLevelOffset != 0)
                continue;
            for (const auto &tile : layer.visibleTiles) {
                tiles.emplace(tile.tileInfo.zoomIdentifier, tile.tileInfo.x, tile.tileInfo.y);
            }
        }
        return tiles;
    };
    const auto normal = select(false);
    REQUIRE(normal.size() > 10);
    CHECK(select(true) == normal);
}

TEST_CASE("MapCamera3d picking stays finite with horizon-scale automatic depth", "[camera-depth]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto renderingContext = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(nullptr, nullptr, renderingContext);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62.0f, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    const double altitude = GENERATE(500.0, 4000.0, 50000.0);
    const float pitch = GENERATE(-10.0f, -89.0f);
    camera->setPoseCamera(Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0447, 46.5326, altitude), 0.0f, pitch, 0.0f, 72.0f);
    const auto hit = camera->coordFromScreenPosition(Vec2F(500, 500));
    CAPTURE(altitude, pitch, hit.systemIdentifier, hit.x, hit.y);
    REQUIRE(hit.systemIdentifier == CoordinateSystemIdentifiers::EPSG4326());
    CHECK(std::isfinite(hit.x));
    CHECK(std::isfinite(hit.y));
    const auto pixel = camera->screenPosFromCoord(hit);
    CHECK(pixel.x == Catch::Approx(500.0).margin(0.2));
    CHECK(pixel.y == Catch::Approx(500.0).margin(0.2));
}

TEST_CASE("Extrusion replacement keeps parent coverage until all children are ready", "[fill-extrusion]") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.maskTile = true;
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>(
        "extrusion", "test://{z}/{x}/{y}", std::nullopt, zoomInfo,
        Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 2));
    auto source = std::make_shared<TestTiled2dMapVectorSource>(
        config, std::make_shared<TestScheduler>(), std::vector<std::shared_ptr<LoaderInterface>>{});
    const Tiled2dMapTileInfo parent(RectCoord(Coord(3857, 0, 2, 0), Coord(3857, 2, 0, 0)), 0, 0, 0, 1, 1);
    source->seedTileForTest(parent, true);
    std::unordered_set<Tiled2dMapTileInfo> children;
    for (int i = 0; i < 4; ++i) {
        int x = i % 2, y = i / 2;
        Tiled2dMapTileInfo child(RectCoord(Coord(3857, x, 2-y, 0), Coord(3857, x+1, 1-y, 0)), x, y, 0, 2, 2);
        children.insert(child);
        source->seedTileForTest(child, true);
        source->prepareExtrusionReplacementForTest(2);
        source->updateTileMasksForTest();
        std::unordered_set<Tiled2dMapTileInfo> visible;
        for (const auto &[tile, state] : source->getCurrentTileStates()) {
            if (state == TileState::VISIBLE) visible.insert(tile);
        }
        if (i < 3) {
            // Ground rendering intentionally mixes a partly masked parent with ready children.
            CHECK(visible.count(parent) == 1);
            CHECK(visible.count(child) == 1);
            CHECK(selectExtrusionTileCoverage(visible) == std::unordered_set<Tiled2dMapTileInfo>{parent});
        } else {
            CHECK(visible.count(parent) == 0);
            CHECK(selectExtrusionTileCoverage(visible) == children);
        }
    }
}

TEST_CASE("Terrain pose turning back reuses loaded tiles without new requests", "[tile-demand][pose-cache]") {
    const auto scheduler = std::make_shared<TestScheduler>();
    const auto loader = std::make_shared<CountingTileLoader>();
    const auto source = makeTerrainGlobeSource(scheduler, {loader}, false, 20);
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    source->scheduleCapturedTiles = true;
    const auto look = [&](double heading) {
        const auto cam = makePoseCamera(8, 47, 430, 0, 72, 1179.0 / 2556, 2000000, 460, 1179, heading);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1179,
                               2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
        scheduler->drain();
        // The layer reports every loaded tile ready, as a renderer does once its graphics exist.
        std::vector<Tiled2dMapVersionedTileInfo> ready;
        for (const auto &tile : source->getCurrentTiles()) ready.emplace_back(tile, 0);
        source->setTilesReady(ready);
        return source->getCurrentTiles();
    };

    const auto north = look(0);
    REQUIRE(!north.empty());

    // A small turn keeps every loaded tile the pose still selects instead of requesting it again.
    const size_t beforeSmallTurn = loader->requests.size();
    look(2);
    const std::set<std::string> smallTurnRequests(loader->requests.begin() + beforeSmallTurn, loader->requests.end());
    for (const auto &tile : north) {
        if (source->getCurrentTiles().count(tile) == 0) continue;
        CHECK(smallTurnRequests.count("test-data://tile/" + std::to_string(tile.zoomIdentifier) + "/" + std::to_string(tile.x) + "/" +
                                      std::to_string(tile.y)) == 0);
    }
    look(0);
    const size_t northRequests = loader->requests.size();
    look(180);
    const size_t turnedRequests = loader->requests.size();
    CHECK(turnedRequests > northRequests);

    // Turning back shows the view's tiles again from the cache, without requesting them again.
    const auto back = look(0);
    size_t selected = 0;
    for (const auto &layer : source->capturedLayers) {
        if (layer.targetZoomLevelOffset < -1) continue;
        for (const auto &entry : layer.visibleTiles) {
            // Tiles the loader had no data for stay unloaded in both views.
            if (north.count(entry.tileInfo) == 0) continue;
            ++selected;
            CHECK(back.count(entry.tileInfo) == 1);
        }
    }
    CHECK(selected > 0);
    CHECK(loader->requests.size() == turnedRequests);
}

namespace {
struct PoseCacheBudgetScope {
    explicit PoseCacheBudgetScope(int64_t bytes) { TileCacheMemory::setPoseTileCacheBudget(bytes); }
    ~PoseCacheBudgetScope() { TileCacheMemory::setPoseTileCacheBudget(192ll * 1024 * 1024); }
};

struct PoseLooker {
    std::shared_ptr<TestScheduler> scheduler = std::make_shared<TestScheduler>();
    std::shared_ptr<CountingTileLoader> loader = std::make_shared<CountingTileLoader>();
    std::shared_ptr<TerrainGlobeTestSource> source = makeTerrainGlobeSource(scheduler, {loader}, false, 20);
    PoseLooker() {
        source->mailbox = std::make_shared<Mailbox>(scheduler);
        source->scheduleCapturedTiles = true;
    }
    // Loads a view and reports its tiles ready until the source stops changing (idle refinement included).
    std::unordered_set<Tiled2dMapTileInfo> look(double heading, double altitude = 430) {
        const auto cam = makePoseCamera(8, 47, altitude, 0, 72, 1179.0 / 2556, 2000000, 460, 1179, heading);
        source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1179,
                               2556, 0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
        settle();
        return source->getCurrentTiles();
    }
    void settle() {
        for (int round = 0; round < 12; ++round) {
            scheduler->drain();
            std::vector<Tiled2dMapVersionedTileInfo> ready;
            for (const auto &tile : source->getCurrentTiles()) ready.emplace_back(tile, 0);
            source->setTilesReady(ready);
        }
        scheduler->drain();
    }
};
} // namespace

TEST_CASE("Terrain pose tile cache keeps to its byte budget", "[pose-cache]") {
    // Four tiles at the default estimate of 256 kB per cached result.
    PoseCacheBudgetScope budget(1024 * 1024);
    PoseLooker view;
    view.look(0);
    view.look(180);
    CHECK(view.source->poseCacheTiles() <= 4);
    CHECK(view.source->poseCacheBytesHeld() <= 1024 * 1024);
    const size_t turned = view.loader->requests.size();
    // The north view no longer fits, so turning back requests most of it again.
    view.look(0);
    CHECK(view.loader->requests.size() > turned + 4);
}

TEST_CASE("Trimming the tile cache memory drops cached pose tiles", "[pose-cache]") {
    PoseLooker view;
    view.look(0);
    view.look(180);
    REQUIRE(view.source->poseCacheTiles() > 0);
    TileCacheMemory::trim();
    const size_t turned = view.loader->requests.size();
    view.look(0);
    CHECK(view.loader->requests.size() > turned);
}

TEST_CASE("Pose tile caches of all sources share one byte budget", "[pose-cache]") {
    const int64_t before = TileCacheMemoryState::poseTileCacheBytes.load();
    PoseCacheBudgetScope budget(1024 * 1024);
    PoseLooker first;
    PoseLooker second;
    for (auto *view : {&first, &second}) {
        view->look(0);
        view->look(180);
    }
    const auto held = first.source->poseCacheBytesHeld() + second.source->poseCacheBytesHeld();
    CHECK(held > 0);
    CHECK(held <= 1024 * 1024);
    CHECK(TileCacheMemoryState::poseTileCacheBytes.load() - before == static_cast<int64_t>(held));
}

TEST_CASE("Raising the pose cache budget keeps cached tiles", "[pose-cache]") {
    PoseCacheBudgetScope budget(4 * 1024 * 1024);
    PoseLooker view;
    view.look(0);
    view.look(180);
    const size_t cached = view.source->poseCacheTiles();
    REQUIRE(cached > 0);
    TileCacheMemory::setPoseTileCacheBudget(8 * 1024 * 1024);
    view.look(180);
    CHECK(view.source->poseCacheTiles() == cached);
    // A smaller budget evicts down to it.
    TileCacheMemory::setPoseTileCacheBudget(512 * 1024);
    view.look(180);
    CHECK(view.source->poseCacheBytesHeld() <= 512 * 1024);
}

TEST_CASE("Leaving the pose camera releases the pose tile cache", "[pose-cache]") {
    const int64_t before = TileCacheMemoryState::poseTileCacheBytes.load();
    PoseLooker view;
    view.look(0);
    view.look(180);
    REQUIRE(view.source->poseCacheTiles() > 0);
    const auto cam = makeOrbitCamera(8.0, 47.0, 1.2, 42.0, 1.0);
    view.source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1000.0f,
                                1000.0f, 0.0f, Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.0, 47.0, 0.0), 100000.0,
                                cam.cameraPosition, MapCamera3dMode::ORBIT);
    CHECK(view.source->poseCacheTiles() == 0);
    CHECK(TileCacheMemoryState::poseTileCacheBytes.load() == before);
}

TEST_CASE("Idle terrain poses refine the turning surround step by step", "[pose-surround]") {
    PoseLooker view;
    const auto cam = makePoseCamera(8, 47, 430, 0, 72, 1179.0 / 2556, 2000000, 460, 1179, 0);
    view.source->onCameraChange(cam.viewMatrix, cam.projectionMatrix, cam.origin, cam.verticalFov, cam.horizontalFov, 1179, 2556,
                                0, cam.focus, cam.zoom, cam.cameraPosition, MapCamera3dMode::POSE);
    view.scheduler->drain();
    // Nothing is ready yet, so the surround stays coarse.
    CHECK(view.source->surroundRefinement() == 0);
    const size_t firstDemand = view.source->getCurrentTiles().size();

    view.settle();
    // One level per idle round, down to three levels below the desired level. Whether that adds tiles
    // depends on the view; it never drops any.
    CHECK(view.source->surroundRefinement() == 5);
    CHECK(view.source->getCurrentTiles().size() >= firstDemand);

    // Turning keeps the refinement; moving the eye restarts it.
    view.look(90);
    CHECK(view.source->surroundRefinement() == 5);
    const auto moved = makePoseCamera(8.01, 47, 430, 0, 72, 1179.0 / 2556, 2000000, 460, 1179, 90);
    view.source->onCameraChange(moved.viewMatrix, moved.projectionMatrix, moved.origin, moved.verticalFov, moved.horizontalFov,
                                1179, 2556, 0, moved.focus, moved.zoom, moved.cameraPosition, MapCamera3dMode::POSE);
    CHECK(view.source->surroundRefinement() == 0);
}

namespace {
double maskArea(const std::vector<PolygonCoord> &masks) {
    double area = 0.0;
    for (const auto &mask : masks) {
        TileMaskBounds bounds;
        bounds.add(mask);
        area += (bounds.maxX - bounds.minX) * (bounds.maxY - bounds.minY);
    }
    return area;
}

PolygonCoord rectPolygon(double minX, double minY, double maxX, double maxY) {
    return TileMaskRect{minX, minY, maxX, maxY}.toPolygon(3857);
}
} // namespace

TEST_CASE("Tile mask rectangles subtract covered tiles", "[tile-masks]") {
    const TileMaskRect parent{0, 0, 2, 2};

    // One covered quadrant leaves an L: two rectangles after merging, three quarters of the area.
    const auto withQuadrant = TileMaskRects::uncovered(parent, {{0, 0, 1, 1}});
    CHECK(withQuadrant.size() == 2);
    double area = 0.0;
    for (const auto &piece : withQuadrant) area += piece.width() * piece.height();
    CHECK(area == Catch::Approx(3.0));

    // Two quadrants of one column merge back into a single half.
    const auto withColumn = TileMaskRects::uncovered(parent, {{0, 0, 1, 1}, {0, 1, 1, 2}});
    REQUIRE(withColumn.size() == 1);
    CHECK(withColumn[0].minX == Catch::Approx(1.0));
    CHECK(withColumn[0].width() * withColumn[0].height() == Catch::Approx(2.0));

    // All four children cover the parent, even with child bounds that differ by rounding.
    const double e = 1e-12;
    CHECK(TileMaskRects::uncovered(parent, {{0, 0, 1 + e, 1}, {1 - e, 0, 2, 1 - e}, {0, 1, 1, 2 + e}, {1, 1 + e, 2, 2}}).empty());

    // Neighbours that only touch an edge leave the tile whole.
    const auto touching = TileMaskRects::uncovered(parent, {{2, 0, 4, 2}, {0, 2, 2, 4}});
    REQUIRE(touching.size() == 1);
    CHECK(touching[0].width() * touching[0].height() == Catch::Approx(4.0));
}

TEST_CASE("Tiled2dMapSource masks coarser tiles by the ready finer tiles", "[tile-masks]") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.maskTile = true;
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("masks", "test://{z}/{x}/{y}", std::nullopt, zoomInfo,
                                                                  Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 2));
    auto source = std::make_shared<TestTiled2dMapVectorSource>(config, std::make_shared<TestScheduler>(),
                                                               std::vector<std::shared_ptr<LoaderInterface>>{});
    const Tiled2dMapTileInfo parent(RectCoord(Coord(3857, 0, 2, 0), Coord(3857, 2, 0, 0)), 0, 0, 0, 1, 1);
    std::vector<Tiled2dMapTileInfo> children;
    for (int i = 0; i < 4; ++i) {
        const int x = i % 2, y = i / 2;
        children.emplace_back(RectCoord(Coord(3857, x, 2 - y, 0), Coord(3857, x + 1, 1 - y, 0)), x, y, 0, 2, 2);
    }
    source->seedTileForTest(parent, true);
    source->seedTileForTest(children[0], true);
    source->seedTileForTest(children[1], false);
    source->setMaskViewForTest(2, {rectPolygon(-10, -10, 10, 10)});

    auto stateOf = [&](const Tiled2dMapTileInfo &tile) {
        for (const auto &[info, state] : source->getCurrentTileStates()) {
            if (info == tile) return state;
        }
        FAIL("tile missing");
        return TileState::CACHED;
    };

    source->updateTileMasksForTest();
    CHECK(stateOf(children[0]) == TileState::VISIBLE);
    CHECK(maskArea(source->tileMasksForTest(children[0])) == Catch::Approx(1.0));
    CHECK(stateOf(children[1]) == TileState::IN_SETUP);
    // The parent draws everything the ready child does not.
    CHECK(stateOf(parent) == TileState::VISIBLE);
    CHECK(maskArea(source->tileMasksForTest(parent)) == Catch::Approx(3.0));

    // The rest of the parent is off screen.
    source->setMaskViewForTest(2, {rectPolygon(-0.5, 1.2, 0.8, 1.9)});
    source->updateTileMasksForTest();
    CHECK(stateOf(parent) == TileState::CACHED);

    // Ready children covering all of it replace the parent.
    source->setMaskViewForTest(2, {rectPolygon(-10, -10, 10, 10)});
    for (const auto &child : children) {
        source->seedTileForTest(child, true);
    }
    source->updateTileMasksForTest();
    CHECK(stateOf(parent) == TileState::CACHED);
}

TEST_CASE("Tiled2dMapSource recomputes masks once for tiles that become ready together", "[tile-masks]") {
    auto zoomInfo = Tiled2dMapVectorLayerConfig::defaultMapZoomInfo();
    zoomInfo.maskTile = true;
    auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("masks", "test://{z}/{x}/{y}", std::nullopt, zoomInfo,
                                                                  Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(0, 2));
    auto scheduler = std::make_shared<TestScheduler>();
    auto source = std::make_shared<TestTiled2dMapVectorSource>(config, scheduler, std::vector<std::shared_ptr<LoaderInterface>>{});
    source->mailbox = std::make_shared<Mailbox>(scheduler);
    const Tiled2dMapTileInfo a(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 1, 1);
    const Tiled2dMapTileInfo b(RectCoord(Coord(3857, 1, 1, 0), Coord(3857, 2, 0, 0)), 1, 0, 0, 1, 1);
    source->seedTileForTest(a, false);
    source->seedTileForTest(b, false);
    source->setMaskViewForTest(1, {rectPolygon(-10, -10, 10, 10)});
    source->updateTileMasksForTest();
    const auto updatesBefore = source->tileUpdates;

    source->setTileReady(Tiled2dMapVersionedTileInfo(a, 0));
    source->setTileReady(Tiled2dMapVersionedTileInfo(b, 0));
    // Nothing is recomputed or reported until the queued update runs.
    CHECK(source->tileUpdates == updatesBefore);
    for (const auto &[tile, state] : source->getCurrentTileStates()) {
        CHECK(state == TileState::IN_SETUP);
    }

    scheduler->drain();
    CHECK(source->tileUpdates == updatesBefore + 1);
    for (const auto &[tile, state] : source->getCurrentTileStates()) {
        CHECK(state == TileState::VISIBLE);
    }
}
