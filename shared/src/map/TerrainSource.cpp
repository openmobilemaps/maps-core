#include "TerrainSource.h"
#include "MapTerrain.h"
#include "MapCameraInterface.h"
#include "Tiled2dMapLayer.h"
#include "Tiled2dMapRasterDemSource.h"
#include "LoaderHelper.h"
#include "Logger.h"
#include "TavIndexInterface.h"
#include <cmath>
#include <stdexcept>

namespace {
class TerrainSourceAttachment final : public Tiled2dMapLayer,
                                      public Tiled2dMapRasterSourceListener,
                                      public ActorObject {
public:
    TerrainSourceAttachment(std::shared_ptr<Tiled2dMapLayerConfig> config,
                            std::vector<std::shared_ptr<LoaderInterface>> loaders,
                            RasterDemEncoding encoding, double exaggeration, std::optional<std::string> availabilityUrl)
        : config(std::move(config)), loaders(std::move(loaders)), encoding(encoding), exaggeration(exaggeration),
          availabilityUrl(std::move(availabilityUrl)) {}

    void onAdded(const std::shared_ptr<MapInterface> &map, int32_t index) override {
        mailbox = std::make_shared<Mailbox>(map->getScheduler());
        provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), exaggeration, encoding);
        auto self = std::static_pointer_cast<TerrainSourceAttachment>(shared_from_this());
        auto dem = std::make_shared<Tiled2dMapRasterDemSource>(
            map->getMapConfig(), config, map->getCoordinateConverterHelper(), map->getScheduler(), loaders,
            WeakActor<Tiled2dMapRasterSourceListener>(mailbox, self), map->getCamera()->getScreenDensityPpi(),
            config->getLayerName(), provider->decodeFactors(), provider->decodeShift(),
            map->getGraphicsObjectFactory());
        source = Actor<Tiled2dMapRasterSource>(std::make_shared<Mailbox>(map->getScheduler()),
                                              std::static_pointer_cast<Tiled2dMapRasterSource>(dem));
        source.unsafe()->setDisplacedTerrainTileSelectionEnabled(true);
        source.unsafe()->setTerrainElevationProvider(provider);
        setSourceInterfaces({source.weakActor<Tiled2dMapSourceInterface>()});
        Tiled2dMapLayer::onAdded(map, index);
        auto terrain = terrainForMap(map);
        std::atomic_store(&mapTerrain, terrain);
        terrain->setSource(this, MapTerrain::SourceKind::explicitSource, index, provider,
                           config->getCoordinateSystemIdentifier());

        if (!availabilityUrl || availabilityUrl->empty()) return;
        const WeakActor<TerrainSourceAttachment> attachment(mailbox, self);
        const auto crs = config->getCoordinateSystemIdentifier();
        try {
            LoaderHelper::loadDataAsync(*availabilityUrl, std::nullopt, loaders).then(
                [attachment, crs](djinni::Future<DataLoaderResult> result) {
                    std::shared_ptr<TavIndexInterface> availability;
                    try {
                        const auto response = result.get();
                        if (response.status == LoaderStatus::OK && response.data) {
                            availability = TavIndexInterface::parse(*response.data);
                        }
                    } catch (const std::exception &error) {
                        LogError <<= std::string("Terrain availability: ") + error.what();
                    }
                    if (availability && availability->crs() == crs) {
                        if (attachment) {
                            // Serialize with attachment removal and the initial pause before refreshing the camera.
                            attachment.message(MailboxExecutionEnvironment::graphics,
                                               MFN(&TerrainSourceAttachment::applyAvailability), availability);
                        }
                    } else {
                        LogError <<= "Could not apply terrain availability; tiles will be discovered by request";
                    }
                });
        } catch (const std::exception &error) {
            LogError <<= std::string("Could not start terrain availability request: ") + error.what();
        }
    }

    void applyAvailability(const std::shared_ptr<TavIndexInterface> &availability) {
        if (!std::atomic_load(&mapTerrain)) return;
        source.message(MFN(&Tiled2dMapSourceInterface::setTileAvailability), availability);
        if (auto camera = mapInterface->getCamera()) camera->notifyListenerBoundsChange();
    }

    void onRemoved() override {
        if (auto terrain = std::atomic_exchange(&mapTerrain, std::shared_ptr<MapTerrain>{})) {
            terrain->removeSource(this);
        }
        Tiled2dMapLayer::onRemoved();
    }

    void resume() override {
        Tiled2dMapLayer::resume();
        if (mapInterface) {
            if (auto camera = mapInterface->getCamera()) camera->notifyListenerBoundsChange();
        }
    }

    void onLoadingTilesUpdated(const std::string &, std::vector<::RectCoord> loadingTileBounds) override {
        if (const auto terrain = std::atomic_load(&mapTerrain)) terrain->onLoadingTilesUpdated(this, loadingTileBounds);
    }

    void onTilesUpdated(const std::string &, VectorSet<Tiled2dMapRasterTileInfo> tiles) override {
        const auto terrain = std::atomic_load(&mapTerrain);
        if (!terrain) return;
        provider->onTilesUpdated(tiles);
        terrain->onTilesUpdated(this, tiles);
        std::vector<Tiled2dMapVersionedTileInfo> ready;
        ready.reserve(tiles.size());
        for (const auto &tile : tiles) ready.push_back(tile.tileInfo);
        source.message(MFN(&Tiled2dMapRasterSource::setTilesReady), std::move(ready));
    }

    LayerReadyState isReadyToRenderOffscreen() override {
        const auto state = Tiled2dMapLayer::isReadyToRenderOffscreen();
        if (state != LayerReadyState::READY) return state;
        const auto terrain = std::atomic_load(&mapTerrain);
        const auto field = terrain ? terrain->heightField() : nullptr;
        return field && field->isSupported() && !field->isUpToDate()
                   ? LayerReadyState::NOT_READY : LayerReadyState::READY;
    }

    void update() override {}
    std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override { return {}; }

private:
    const std::shared_ptr<Tiled2dMapLayerConfig> config;
    const std::vector<std::shared_ptr<LoaderInterface>> loaders;
    const RasterDemEncoding encoding;
    const double exaggeration;
    const std::optional<std::string> availabilityUrl;
    Actor<Tiled2dMapRasterSource> source;
    std::shared_ptr<Tiled2dMapElevationProvider> provider;
    std::shared_ptr<MapTerrain> mapTerrain;
};
}

TerrainSource::TerrainSource(std::shared_ptr<Tiled2dMapLayerConfig> config,
                             std::vector<std::shared_ptr<LoaderInterface>> loaders,
                             RasterDemEncoding encoding, double exaggeration, std::optional<std::string> availabilityUrl)
    : config(std::move(config)), loaders(std::move(loaders)), encoding(encoding), exaggeration(exaggeration),
      availabilityUrl(std::move(availabilityUrl)) {
    if (!this->config) throw std::invalid_argument("Terrain sources require a tile config");
    if (!std::isfinite(exaggeration) || exaggeration < 0) {
        throw std::invalid_argument("Terrain exaggeration must be finite and nonnegative");
    }
    if (encoding != RasterDemEncoding::MAPBOX && encoding != RasterDemEncoding::TERRARIUM) {
        throw std::invalid_argument("Unsupported terrain DEM encoding");
    }
    const Tiled2dMapElevationProvider decoder(nullptr, exaggeration, encoding);
    const auto factors = decoder.decodeFactors();
    if (!std::isfinite(factors.x) || !std::isfinite(factors.y) || !std::isfinite(factors.z) ||
        !std::isfinite(decoder.getDecodeBaseShift())) {
        throw std::invalid_argument("Terrain exaggeration exceeds the supported decoding range");
    }
    for (const auto &loader : this->loaders) {
        if (!loader) throw std::invalid_argument("Terrain loaders must not be null");
    }
}

std::shared_ptr<Tiled2dMapLayer> TerrainSource::createAttachment() const {
    return std::make_shared<TerrainSourceAttachment>(config, loaders, encoding, exaggeration, availabilityUrl);
}

std::shared_ptr<TerrainSourceInterface> TerrainSourceInterface::create(
    const std::shared_ptr<Tiled2dMapLayerConfig> &config,
    const std::vector<std::shared_ptr<LoaderInterface>> &loaders,
    RasterDemEncoding encoding, double exaggeration, const std::optional<std::string> &availabilityUrl) {
    return std::make_shared<TerrainSource>(config, loaders, encoding, exaggeration, availabilityUrl);
}
