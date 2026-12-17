#include "MapTerrain.h"
#include "MapInterface.h"
#include "MapReadyCallbackInterface.h"
#include "MapScene.h"
#include "CoordinateSystemFactory.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "LayerGroupInterface.h"
#include "MapCameraInterface.h"
#include "SimpleLayerInterface.h"
#include "TerrainSourceInterface.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/LoadingTestLoader.h"
#include "helper/TestScheduler.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>

namespace {
std::shared_ptr<Tiled2dMapElevationProvider> provider() {
    return std::make_shared<Tiled2dMapElevationProvider>(nullptr, 1.0, RasterDemEncoding::MAPBOX);
}

Tiled2dMapRasterTileInfo tile(int32_t x) {
    const RectCoord bounds(Coord(3857, x, 1, 0), Coord(3857, x + 1, 0, 0));
    return {Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, x, 0, 0, 0, 0), 1),
            nullptr, {}, TileState::VISIBLE, 0};
}

class TerrainConsumerLayer final : public SimpleLayerInterface {
public:
    std::shared_ptr<MapTerrain> terrain;
    void onAdded(const std::shared_ptr<MapInterface> &map, int32_t) override {
        terrain = terrainForMap(map);
    }
};

class ReadyCallback final : public MapReadyCallbackInterface {
public:
    std::vector<LayerReadyState> states;
    void stateDidUpdate(LayerReadyState state) override { states.push_back(state); }
};

const std::string availabilityUrl = "test://terrain/coverage.tav";

DataLoaderResult terrainAvailability(bool present = false, int32_t crs = 3857) {
    const auto identifier = static_cast<uint32_t>(crs);
    // The root is absent or a leaf available through zoom 20 (01 + 10100, padded).
    const std::vector<uint8_t> bytes{'T', 'A', 'V', '1', 0, 20, 0, 0,
        static_cast<uint8_t>(identifier), static_cast<uint8_t>(identifier >> 8),
        static_cast<uint8_t>(identifier >> 16), static_cast<uint8_t>(identifier >> 24),
        static_cast<uint8_t>(present ? 0x68 : 0)};
    return {djinni::DataRef(bytes), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr};
}

class TerrainAvailabilityLoader final : public LoadingTestLoader {
public:
    std::vector<std::string> textureRequests;
    std::shared_ptr<djinni::Promise<DataLoaderResult>> pendingAvailability;

    djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url,
                                                 const std::optional<std::string> &etag) override {
        if (pendingAvailability) {
            requests.push_back(url);
            return pendingAvailability->getFuture();
        }
        return LoadingTestLoader::loadDataAsync(url, etag);
    }

    TextureLoaderResult loadTexture(const std::string &url, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        textureRequests.push_back(url);
        return {nullptr, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr};
    }
};

std::shared_ptr<Epsg3857Tiled2dMapLayerConfig> terrainConfig() {
    return std::make_shared<Epsg3857Tiled2dMapLayerConfig>("terrain", "test://terrain/{z}/{x}/{y}.png");
}

std::shared_ptr<MapScene> terrainMap(const std::shared_ptr<TestScheduler> &scheduler) {
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                         scheduler, 62, true);
    map->getCamera()->moveToCenterPositionZoom(Coord(4326, 8, 47, 0), 1000000, false);
    return map;
}

void resumeTerrainMap(const std::shared_ptr<MapScene> &map, const std::shared_ptr<TestScheduler> &scheduler) {
    map->resume();
    scheduler->drainUntil(0);
}
}

TEST_CASE("Vector terrain defines one shared surface with displaced fallback", "[map-terrain]") {
    MapTerrain terrain{std::weak_ptr<MapInterface>{}};
    int displacedOwner = 0, firstVectorOwner = 0, topVectorOwner = 0;
    auto displaced = provider();
    auto first = provider();
    auto top = provider();
    terrain.setSource(&displacedOwner, MapTerrain::SourceKind::displacedRaster, 100, displaced, 3857);
    auto fallbackField = terrain.heightField();
    REQUIRE(fallbackField);
    CHECK(terrain.elevationProvider() == displaced);

    terrain.setSource(&firstVectorOwner, MapTerrain::SourceKind::vectorStyle, 1, first, 3857);
    CHECK(terrain.elevationProvider() == first);
    CHECK(terrain.heightField() != fallbackField);
    terrain.setSource(&topVectorOwner, MapTerrain::SourceKind::vectorStyle, 2, top, 3857);
    CHECK(terrain.elevationProvider() == top);
    const auto sharedField = terrain.heightField();

    SECTION("Removing a secondary source retains the common surface") {
        terrain.removeSource(&displacedOwner);
        terrain.removeSource(&firstVectorOwner);
        CHECK(terrain.heightField() == sharedField);
        CHECK(terrain.elevationProvider() == top);
    }
    SECTION("Removing the selected source restores the next source") {
        terrain.removeSource(&topVectorOwner);
        CHECK(terrain.elevationProvider() == first);
        terrain.removeSource(&firstVectorOwner);
        CHECK(terrain.elevationProvider() == displaced);
        terrain.removeSource(&displacedOwner);
        CHECK_FALSE(terrain.heightField());
        CHECK_FALSE(terrain.elevationProvider());
    }
}

TEST_CASE("Terrain consumers receive current source and selected DEM updates", "[map-terrain]") {
    MapTerrain terrain{std::weak_ptr<MapInterface>{}};
    int selectedOwner = 0, secondaryOwner = 0, consumer = 0;
    const auto selected = provider();
    terrain.setSource(&selectedOwner, MapTerrain::SourceKind::vectorStyle, 2, selected, 3857);
    terrain.onTilesUpdated(&selectedOwner, {tile(0)});
    int references = 0;
    int tileNotifications = 0;
    size_t tileCount = 0;
    std::shared_ptr<TerrainHeightField> receivedField;
    terrain.addConsumer(&consumer, [&] {
        ++references;
        receivedField = terrain.heightField();
    }, [&](const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
        ++tileNotifications;
        tileCount = tiles.size();
    });
    CHECK(references == 1);
    CHECK(receivedField == terrain.heightField());
    CHECK(tileNotifications == 1);
    CHECK(tileCount == 1);

    terrain.setSource(&secondaryOwner, MapTerrain::SourceKind::vectorStyle, 1, provider(), 3857);
    terrain.onTilesUpdated(&secondaryOwner, {tile(0), tile(1)});
    CHECK(references == 1);
    CHECK(tileNotifications == 1);
    terrain.onTilesUpdated(&selectedOwner, {tile(0), tile(1)});
    CHECK(tileNotifications == 2);
    CHECK(tileCount == 2);
    terrain.removeSource(&selectedOwner);
    CHECK(references == 2);
    CHECK(receivedField == terrain.heightField());
    CHECK(tileCount == 2); // The fallback retains its own loaded DEM selection.
    terrain.removeConsumer(&consumer);
    const auto notifications = tileNotifications;
    terrain.onTilesUpdated(&secondaryOwner, {});
    terrain.removeSource(&secondaryOwner);
    CHECK(references == 2);
    CHECK(tileNotifications == notifications);
}

TEST_CASE("Terrain priority follows group draw order before child indices", "[map-terrain]") {
    MapTerrain terrain{std::weak_ptr<MapInterface>{}};
    int lowerGroupChild = 0, higherDirectLayer = 0;
    auto lower = provider();
    auto higher = provider();
    terrain.setSource(&lowerGroupChild, MapTerrain::SourceKind::vectorStyle, 100, lower, 3857, {0, 100});
    terrain.setSource(&higherDirectLayer, MapTerrain::SourceKind::vectorStyle, 1, higher, 3857, {1});
    CHECK(terrain.elevationProvider() == higher);
    terrain.removeSource(&higherDirectLayer);
    CHECK(terrain.elevationProvider() == lower);
}

TEST_CASE("Reloading the selected terrain source replaces its field and discards old tiles", "[map-terrain]") {
    MapTerrain terrain{std::weak_ptr<MapInterface>{}};
    int owner = 0, consumer = 0;
    auto original = provider();
    terrain.setSource(&owner, MapTerrain::SourceKind::vectorStyle, 0, original, 3857);
    terrain.onTilesUpdated(&owner, {tile(0)});
    const auto oldField = terrain.heightField();
    size_t tileCount = 99;
    terrain.addConsumer(&consumer, {}, [&](const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
        tileCount = tiles.size();
    });
    REQUIRE(tileCount == 1);
    const auto replacement = provider();
    terrain.setSource(&owner, MapTerrain::SourceKind::vectorStyle, 0, replacement, 3857);
    CHECK(terrain.heightField() != oldField);
    CHECK(terrain.elevationProvider() == replacement);
    CHECK(tileCount == 0);
    terrain.clear();
    CHECK_FALSE(terrain.heightField());
    CHECK_FALSE(terrain.elevationProvider());
}

TEST_CASE("Layer group children access the same map terrain coordinator", "[map-terrain]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                         scheduler, 160, true);
    auto nestedConsumer = std::make_shared<TerrainConsumerLayer>();
    auto directConsumer = std::make_shared<TerrainConsumerLayer>();
    auto inner = LayerGroupInterface::create({nestedConsumer}, false);
    map->addLayer(inner->asLayerInterface());
    map->addLayer(directConsumer);
    scheduler->drain();
    REQUIRE(nestedConsumer->terrain);
    CHECK(nestedConsumer->terrain == directConsumer->terrain);
    CHECK(nestedConsumer->terrain == map->getMapTerrain());
    int source = 0;
    map->getMapTerrain()->setSource(&source, MapTerrain::SourceKind::vectorStyle, 0, provider(), 3857);
    scheduler->drain();
    REQUIRE(nestedConsumer->terrain->heightField());
    CHECK(nestedConsumer->terrain->heightField() == directConsumer->terrain->heightField());
    map->destroy();
    CHECK_FALSE(nestedConsumer->terrain->heightField());
}

TEST_CASE("Pending terrain registration cannot restore a destroyed map surface", "[map-terrain]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                         scheduler, 160, true);
    auto terrain = map->getMapTerrain();
    int owner = 0;
    terrain->setSource(&owner, MapTerrain::SourceKind::vectorStyle, 0, provider(), 3857);
    REQUIRE(terrain->hasPendingSource());
    CHECK_FALSE(terrain->heightField());
    map->destroy();
    scheduler->drain();
    CHECK_FALSE(terrain->heightField());
    CHECK_FALSE(terrain->elevationProvider());
    CHECK_FALSE(terrain->hasPendingSource());
}

TEST_CASE("Re-registering an unchanged terrain source preserves queued DEM updates", "[map-terrain]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                         scheduler, 160, true);
    auto terrain = map->getMapTerrain();
    int owner = 0, consumer = 0;
    const auto dem = provider();
    terrain->setSource(&owner, MapTerrain::SourceKind::vectorStyle, 0, dem, 3857);
    terrain->onTilesUpdated(&owner, {tile(0)});
    scheduler->drain();
    const auto field = terrain->heightField();
    size_t tileCount = 0;
    terrain->addConsumer(&consumer, {}, [&](const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
        tileCount = tiles.size();
    });
    REQUIRE(tileCount == 1);
    terrain->setSource(&owner, MapTerrain::SourceKind::vectorStyle, 0, dem, 3857);
    terrain->onTilesUpdated(&owner, {tile(0), tile(1)});
    scheduler->drain();
    CHECK(terrain->heightField() == field);
    CHECK(tileCount == 2);
    map->destroy();
}

TEST_CASE("Explicit terrain refreshes a stationary camera after resuming", "[map-terrain][terrain-resume]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = terrainMap(scheduler);
    auto loader = std::make_shared<TerrainAvailabilityLoader>();
    map->resume();
    map->setTerrainSource(TerrainSourceInterface::create(
        terrainConfig(), {loader}, RasterDemEncoding::MAPBOX, 1, std::nullopt));
    scheduler->drainUntil(0);
    REQUIRE_FALSE(loader->textureRequests.empty());
    const auto previousRequests = loader->textureRequests;

    map->pause();
    scheduler->drainUntil(0);
    loader->textureRequests.clear();
    map->getCamera()->moveToCenterPositionZoom(Coord(4326, -122, 37, 0), 1000000, false);
    scheduler->drainUntil(0);
    REQUIRE(loader->textureRequests.empty());

    resumeTerrainMap(map, scheduler);
    REQUIRE_FALSE(loader->textureRequests.empty());
    for (const auto &url : loader->textureRequests) {
        CHECK(std::find(previousRequests.begin(), previousRequests.end(), url) == previousRequests.end());
    }
    map->destroy();
}

TEST_CASE("Map readiness callbacks include explicit terrain outside the layer list", "[map-terrain][map-readiness]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = terrainMap(scheduler);
    const std::shared_ptr<MapInterface> interface = map;
    CHECK(interface->getLayers().empty());
    auto callback = std::make_shared<ReadyCallback>();
    interface->setReadyStateListener(callback);
    map->resume();
    map->prepare();
    CHECK(callback->states == std::vector{LayerReadyState::READY});
    auto loader = std::make_shared<TerrainAvailabilityLoader>();
    loader->pendingAvailability = std::make_shared<djinni::Promise<DataLoaderResult>>();
    map->setTerrainSource(TerrainSourceInterface::create(
        terrainConfig(), {loader}, RasterDemEncoding::MAPBOX, 1, availabilityUrl));
    map->prepare();
    CHECK(callback->states.back() == LayerReadyState::NOT_READY);
    scheduler->drainUntil(0);
    CHECK(interface->getLayers().empty());
    map->prepare();
    CHECK_FALSE(loader->textureRequests.empty());
    CHECK(callback->states.back() == LayerReadyState::ERROR);
    map->setTerrainSource(nullptr);
    scheduler->drainUntil(0);
    map->prepare();
    CHECK(callback->states.back() == LayerReadyState::READY);
    loader->pendingAvailability->setValue(terrainAvailability());
    scheduler->drainUntil(0);
    map->prepare();
    CHECK(callback->states.back() == LayerReadyState::READY);
    CHECK(callback->states.size() == 4);
    map->destroy();
}

TEST_CASE("Explicit terrain loads its availability index before selecting tiles", "[map-terrain][terrain-availability]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = terrainMap(scheduler);
    auto loader = std::make_shared<TerrainAvailabilityLoader>();
    loader->response = [](const auto &) { return terrainAvailability(); };
    auto noopLoader = std::make_shared<LoadingTestLoader>();
    noopLoader->response = [](const auto &) {
        return DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr};
    };
    std::vector<std::shared_ptr<LoaderInterface>> loaders{loader};
    SECTION("The first loader returns the index") {}
    SECTION("A loader that declines the URL falls through to the next loader") {
        loaders.insert(loaders.begin(), noopLoader);
    }
    map->setTerrainSource(TerrainSourceInterface::create(
        terrainConfig(), loaders, RasterDemEncoding::MAPBOX, 1, availabilityUrl));
    scheduler->drainUntil(0);
    REQUIRE(loader->requests == std::vector<std::string>{availabilityUrl});
    CHECK(noopLoader->requests.size() == loaders.size() - 1);
    REQUIRE(map->getMapTerrain()->elevationProvider());
    resumeTerrainMap(map, scheduler);
    CHECK(loader->textureRequests.empty());
    map->destroy();
}

TEST_CASE("Cached terrain availability does not start loading before the first resume", "[map-terrain][terrain-availability]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = terrainMap(scheduler);
    auto loader = std::make_shared<TerrainAvailabilityLoader>();
    loader->response = [](const auto &) { return terrainAvailability(true); };
    map->setTerrainSource(TerrainSourceInterface::create(
        terrainConfig(), {loader}, RasterDemEncoding::MAPBOX, 1, availabilityUrl));
    scheduler->drainUntil(0);
    REQUIRE(loader->requests == std::vector<std::string>{availabilityUrl});
    CHECK(loader->textureRequests.empty());
    resumeTerrainMap(map, scheduler);
    CHECK_FALSE(loader->textureRequests.empty());
    map->destroy();
}

TEST_CASE("Explicit terrain discovers tiles when availability cannot be used", "[map-terrain][terrain-availability]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = terrainMap(scheduler);
    auto loader = std::make_shared<TerrainAvailabilityLoader>();
    std::optional<std::string> url = availabilityUrl;
    SECTION("The index request fails") {}
    SECTION("The index has malformed bytes") {
        loader->response = [](const auto &) {
            return DataLoaderResult{djinni::DataRef(std::string("not a TAV")), std::nullopt,
                                    LoaderStatus::OK, std::nullopt, nullptr};
        };
    }
    SECTION("The index uses another coordinate system") {
        loader->response = [](const auto &) { return terrainAvailability(false, 4326); };
    }
    SECTION("No index URL is supplied") { url = std::nullopt; }
    SECTION("An empty index URL is supplied") { url = ""; }
    auto source = TerrainSourceInterface::create(terrainConfig(), {loader}, RasterDemEncoding::MAPBOX, 1, url);
    map->setTerrainSource(source);
    scheduler->drainUntil(0);
    resumeTerrainMap(map, scheduler);
    CHECK_FALSE(loader->textureRequests.empty());
    CHECK(loader->requests.size() == (!url || url->empty() ? 0 : 1));
    map->destroy();
}

TEST_CASE("Late terrain availability cannot affect a removed attachment", "[map-terrain][terrain-availability]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = terrainMap(scheduler);
    auto loader = std::make_shared<TerrainAvailabilityLoader>();
    loader->pendingAvailability = std::make_shared<djinni::Promise<DataLoaderResult>>();
    map->setTerrainSource(TerrainSourceInterface::create(
        terrainConfig(), {loader}, RasterDemEncoding::MAPBOX, 1, availabilityUrl));
    scheduler->drainUntil(0);
    REQUIRE(loader->requests == std::vector<std::string>{availabilityUrl});
    auto replacementLoader = std::make_shared<TerrainAvailabilityLoader>();
    bool replaced = false;
    SECTION("Clear the terrain") { map->setTerrainSource(nullptr); }
    SECTION("Replace the terrain") {
        replaced = true;
        map->setTerrainSource(TerrainSourceInterface::create(
            terrainConfig(), {replacementLoader}, RasterDemEncoding::MAPBOX, 1, std::nullopt));
    }
    scheduler->drainUntil(0);
    const auto selectedProvider = map->getMapTerrain()->elevationProvider();
    loader->pendingAvailability->setValue(terrainAvailability());
    scheduler->drainUntil(0);
    CHECK(map->getMapTerrain()->elevationProvider() == selectedProvider);
    resumeTerrainMap(map, scheduler);
    CHECK(loader->textureRequests.empty());
    if (replaced) {
        REQUIRE(selectedProvider);
        CHECK_FALSE(replacementLoader->textureRequests.empty());
    } else {
        CHECK_FALSE(selectedProvider);
        CHECK(replacementLoader->textureRequests.empty());
    }
    map->destroy();
}
