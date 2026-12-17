/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <stdexcept>
#include "vtzero/vector_tile.hpp"
#include "Tiled2dMapVectorLayer.h"
#include "GeobufParser.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "RasterVectorLayerDescription.h"
#include "RasterDemSourceDescription.h"
#include "Tiled2dMapRasterDemSource.h"
#include "LineVectorLayerDescription.h"
#include "PolygonVectorLayerDescription.h"
#include "SymbolVectorLayerDescription.h"
#include "BackgroundVectorLayerDescription.h"
#include "VectorTileGeometryHandler.h"
#include "Tiled2dMapVectorBackgroundSubLayer.h"
#include "Polygon2dInterface.h"
#include "MapCamera3d.h"
#include "MapTerrain.h"
#include "MapCameraInterface.h"
#include "QuadMaskObject.h"
#include "PolygonMaskObject.h"
#include "CoordinatesUtil.h"
#include "RenderPass.h"
#include "RenderObject.h"
#include "RasterMaskRenderObject.h"
#include "DataLoaderResult.h"
#include "TextureLoaderResult.h"
#include "PolygonCompare.h"
#include "LoaderHelper.h"
#include "Tiled2dMapVectorPolygonTile.h"
#include "Tiled2dMapVectorLineTile.h"
#include "Tiled2dMapVectorRasterTile.h"
#include "SpriteData.h"
#include "DateHelper.h"
#include "Tiled2dMapVectorBackgroundSubLayer.h"
#include "Tiled2dMapVectorSourceTileDataManager.h"
#include "Tiled2dMapVectorSourceRasterTileDataManager.h"
#include "Tiled2dMapVectorSourceVectorTileDataManager.h"
#include "Tiled2dMapVectorSourceSymbolDataManager.h"
#include "Tiled2dMapVectorSourceSymbolCollisionManager.h"
#include "Tiled2dMapVectorInteractionManager.h"
#include <charconv>
#include "Tiled2dMapVectorReadyManager.h"
#include "Tiled2dMapZoomInfoOverridesHelper.h"
#include "Tiled2dVectorGeoJsonSource.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "GeoJsonVTFactory.h"
#include "VectorLayerFeatureCoordInfo.h"

#include "Epsg2056Tiled2dMapLayerConfig.h"
#include "Epsg21781Tiled2dMapLayerConfig.h"
#include "Logger.h"
#include "CoordinateSystemIdentifiers.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "Epsg4326Tiled2dMapLayerConfig.h"
#include <algorithm>
#include <cassert>
#include <optional>

namespace {


// Declared availability ("availability" in the style JSON). The source's own maxZoom is what
// exists everywhere; each region extends that inside its bounds. So a tile is available if it is
// at or above the global maxZoom, or if it falls in a region that reaches its zoom.
//
// Evaluated against the tile's own bounds, which tile selection has already converted into the
// layer's coordinate system -- so are the declared rects, once, up front.
template <typename SourceT>
void applyDeclaredAvailability(int globalMaxZoom, const std::vector<VectorMapSourceAvailability> &availability,
                               const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                               int32_t layerSystemId, const std::shared_ptr<SourceT> &source) {
    if (availability.empty() || !source) {
        return;
    }

    struct Region {
        int maxZoom;
        double minX, maxX, minY, maxY;
    };
    auto regions = std::make_shared<std::vector<Region>>();
    for (const auto &entry : availability) {
        const auto converted = conversionHelper->convertRect(layerSystemId, entry.bounds);
        regions->push_back({entry.maxZoom, std::min(converted.topLeft.x, converted.bottomRight.x),
                            std::max(converted.topLeft.x, converted.bottomRight.x),
                            std::min(converted.topLeft.y, converted.bottomRight.y),
                            std::max(converted.topLeft.y, converted.bottomRight.y)});
    }

    source->setTileAvailabilityProvider([globalMaxZoom, regions](const Tiled2dMapTileInfo &tile) -> std::optional<bool> {
        if (tile.zoomIdentifier <= globalMaxZoom) {
            return true; // available everywhere
        }

        const double tileMinX = std::min(tile.bounds.topLeft.x, tile.bounds.bottomRight.x);
        const double tileMaxX = std::max(tile.bounds.topLeft.x, tile.bounds.bottomRight.x);
        const double tileMinY = std::min(tile.bounds.topLeft.y, tile.bounds.bottomRight.y);
        const double tileMaxY = std::max(tile.bounds.topLeft.y, tile.bounds.bottomRight.y);

        for (const auto &region : *regions) {
            if (tile.zoomIdentifier > region.maxZoom) {
                continue;
            }
            const bool intersects = tileMaxX >= region.minX && tileMinX <= region.maxX && tileMaxY >= region.minY &&
                                    tileMinY <= region.maxY;
            if (intersects) {
                return true;
            }
        }
        // Deeper than the source goes everywhere, and outside every region that goes deeper.
        return false;
    });
}

template <typename SourceT>
void applySourceAvailability(const std::shared_ptr<VectorMapSourceDescription> &sourceDesc,
                             const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                             int32_t layerSystemId, const std::shared_ptr<SourceT> &source) {
    if (!sourceDesc || !source) {
        return;
    }
    if (sourceDesc->availabilityIndex) {
        // Exact, per tile, so it answers on its own rather than being unioned with the rectangles.
        // The file states which tile scheme it was built from; the same x/y/zoom mean different
        // ground under a different one, so a mismatch is ignored rather than silently believed.
        auto fileCrs = sourceDesc->availabilityIndex->crs();
        if (fileCrs != layerSystemId) {
            LogError << "Ignoring the tile availability file for source " << sourceDesc->identifier << ": it describes crs "
                     << fileCrs << ", the layer uses " <<= layerSystemId;
            return;
        }
        auto index = sourceDesc->availabilityIndex;
        source->setTileAvailabilityProvider([index](const Tiled2dMapTileInfo &tile) -> std::optional<bool> {
            return index->isAvailable(tile.x, tile.y, tile.zoomIdentifier);
        });
        return;
    }
    if (!sourceDesc->availability.empty()) {
        applyDeclaredAvailability(sourceDesc->maxZoom, sourceDesc->availability, conversionHelper, layerSystemId, source);
    }
}

constexpr double TILE_COVERAGE_EPSILON = 1e-9;

struct TileCoverageRect {
    double minX;
    double maxX;
    double minY;
    double maxY;
};

bool hasArea(const TileCoverageRect &rect) {
    return rect.maxX - rect.minX > TILE_COVERAGE_EPSILON && rect.maxY - rect.minY > TILE_COVERAGE_EPSILON;
}

TileCoverageRect coverageRect(const Tiled2dMapTileInfo &tile) {
    return {
        std::min(tile.bounds.topLeft.x, tile.bounds.bottomRight.x),
        std::max(tile.bounds.topLeft.x, tile.bounds.bottomRight.x),
        std::min(tile.bounds.topLeft.y, tile.bounds.bottomRight.y),
        std::max(tile.bounds.topLeft.y, tile.bounds.bottomRight.y)
    };
}

std::optional<TileCoverageRect> intersection(const TileCoverageRect &a, const TileCoverageRect &b) {
    TileCoverageRect result {
        std::max(a.minX, b.minX),
        std::min(a.maxX, b.maxX),
        std::max(a.minY, b.minY),
        std::min(a.maxY, b.maxY)
    };
    if (!hasArea(result)) {
        return std::nullopt;
    }
    return result;
}

void appendIfCoveredArea(std::vector<TileCoverageRect> &rects, const TileCoverageRect &rect) {
    if (hasArea(rect)) {
        rects.push_back(rect);
    }
}

std::vector<TileCoverageRect> subtractRect(const TileCoverageRect &uncovered, const TileCoverageRect &covered) {
    const auto overlap = intersection(uncovered, covered);
    if (!overlap) {
        return {uncovered};
    }

    std::vector<TileCoverageRect> result;
    appendIfCoveredArea(result, {uncovered.minX, overlap->minX, uncovered.minY, uncovered.maxY});
    appendIfCoveredArea(result, {overlap->maxX, uncovered.maxX, uncovered.minY, uncovered.maxY});
    appendIfCoveredArea(result, {overlap->minX, overlap->maxX, uncovered.minY, overlap->minY});
    appendIfCoveredArea(result, {overlap->minX, overlap->maxX, overlap->maxY, uncovered.maxY});
    return result;
}

}

Tiled2dMapVectorLayer::Tiled2dMapVectorLayer(const std::string &layerName,
                                             const std::optional<std::string> &remoteStyleJsonUrl,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                             const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                                             const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides,
                                             const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate,
                                             const std::unordered_map<std::string, std::string> & sourceUrlParams,
                                             const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider) :
        Tiled2dMapLayer(),
        layerName(layerName),
        remoteStyleJsonUrl(remoteStyleJsonUrl),
        loaders(loaders),
        fontLoader(fontLoader),
        stringTable(std::make_shared<StringInterner>(ValueKeys::newStringInterner())),
        zoomInfoOverrides(zoomInfoOverrides),
        featureStateManager(std::make_shared<Tiled2dMapVectorStateManager>(*stringTable)),
        symbolDelegate(symbolDelegate),
        sourceUrlParams(sourceUrlParams),
        localDataProvider(localDataProvider)
        {}

Tiled2dMapVectorLayer::Tiled2dMapVectorLayer(const std::string &layerName,
                                             const std::optional<std::string> &remoteStyleJsonUrl,
                                             const std::optional<std::string> &fallbackStyleJsonString,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                             const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                                             const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides,
                                             const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate,
                                             const std::unordered_map<std::string, std::string> & sourceUrlParams,
                                             const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider) :
        Tiled2dMapLayer(),
        layerName(layerName),
        remoteStyleJsonUrl(remoteStyleJsonUrl),
        fallbackStyleJsonString(fallbackStyleJsonString),
        loaders(loaders),
        fontLoader(fontLoader),
        stringTable(std::make_shared<StringInterner>(ValueKeys::newStringInterner())),
        zoomInfoOverrides(zoomInfoOverrides),
        featureStateManager(std::make_shared<Tiled2dMapVectorStateManager>(*stringTable)),
        symbolDelegate(symbolDelegate),
        sourceUrlParams(sourceUrlParams),
        localDataProvider(localDataProvider)
        {}


Tiled2dMapVectorLayer::Tiled2dMapVectorLayer(const std::string &layerName,
                                             const std::shared_ptr<VectorMapDescription> &mapDescription,
                                             const std::shared_ptr<StringInterner> &stringTable,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                             const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                                             const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides,
                                             const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate,
                                             const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider,
                                             const std::unordered_map<std::string, std::string> & sourceUrlParams
                                             ) :
        Tiled2dMapLayer(),
        layerName(layerName),
        loaders(loaders),
        fontLoader(fontLoader),
        stringTable(stringTable),
        zoomInfoOverrides(zoomInfoOverrides),
        featureStateManager(std::make_shared<Tiled2dMapVectorStateManager>(*stringTable)),
        symbolDelegate(symbolDelegate),
        localDataProvider(localDataProvider),
		sourceUrlParams(sourceUrlParams),
        mapDescription(mapDescription)
        {}

Tiled2dMapVectorLayer::Tiled2dMapVectorLayer(const std::string &layerName,
                                             const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                             const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                                             const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides,
                                             const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate,
                                             const std::unordered_map<std::string, std::string> & sourceUrlParams
                                             ) :
        Tiled2dMapLayer(),
        layerName(layerName),
        loaders(loaders),
        fontLoader(fontLoader),
        stringTable(std::make_shared<StringInterner>(ValueKeys::newStringInterner())),
        zoomInfoOverrides(zoomInfoOverrides),
        featureStateManager(std::make_shared<Tiled2dMapVectorStateManager>(*stringTable)),
        symbolDelegate(symbolDelegate),
        sourceUrlParams(sourceUrlParams)
        {}

void Tiled2dMapVectorLayer::scheduleStyleJsonLoading(int64_t delay) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    const auto scheduler = mapInterface ? mapInterface->getScheduler() : nullptr;
    if (!scheduler || layerIndex < 0 || isLoadingStyleJson || setupReady) return;

    const auto generation = ++styleLoadGeneration;
    std::weak_ptr<Tiled2dMapVectorLayer> weakSelf = std::static_pointer_cast<Tiled2dMapVectorLayer>(shared_from_this());
    scheduler->addTask(std::make_shared<LambdaTask>(
        TaskConfig("Tiled2dMapVectorLayer_loadStyleJson_" + std::to_string(reinterpret_cast<uintptr_t>(this)),
                   delay, TaskPriority::HIGH, ExecutionEnvironment::IO),
        [weakSelf, generation] {
            const auto self = weakSelf.lock();
            if (!self) return;
            {
                std::lock_guard<std::recursive_mutex> lock(self->mapDescriptionMutex);
                if (generation != self->styleLoadGeneration || !self->mapInterface || self->layerIndex < 0 ||
                    self->isLoadingStyleJson || self->setupReady) return;
                self->isLoadingStyleJson = true;
                self->activeStyleLoadGeneration = generation;
            }

            std::optional<TiledLayerError> error;
            try {
                error = self->loadStyleJson();
            } catch (const std::exception &ex) {
                error = TiledLayerError(LoaderStatus::ERROR_OTHER, ex.what(), self->layerName,
                                       self->remoteStyleJsonUrl.value_or(self->layerName), false, std::nullopt);
            } catch (...) {
                error = TiledLayerError(LoaderStatus::ERROR_OTHER, "Unknown style loading exception", self->layerName,
                                       self->remoteStyleJsonUrl.value_or(self->layerName), false, std::nullopt);
            }

            std::unique_lock<std::recursive_mutex> lock(self->mapDescriptionMutex);
            self->isLoadingStyleJson = false;
            if (generation != self->styleLoadGeneration) {
                // A removed layer can have been added again while its old request was still running.
                self->scheduleStyleJsonLoading();
                return;
            }
            if (error && error->isRecoverable) {
                self->scheduleStyleJsonLoading(self->styleRetryDelay);
                self->styleRetryDelay = std::min<int64_t>(self->styleRetryDelay * 2, 32000);
            } else {
                self->styleRetryDelay = 1000;
            }
            self->setStyleLoadingError(error);
            lock.unlock();
            self->notifyStyleLoadingErrors();
            self->updateReadyStateListenerIfNeeded();
            self->didLoadStyleJson(error);
            if (self->mapInterface) self->mapInterface->invalidate();
        }));
}

void Tiled2dMapVectorLayer::setStyleLoadingError(const std::optional<TiledLayerError> &error) {
    const auto previous = styleLoadingError;
    styleLoadingError = error;
    const auto manager = errorManager;
    if (!manager) return;
    styleErrorNotifications.emplace_back([manager, previous, error] {
        if (previous && (!error || previous->url != error->url)) manager->removeError(previous->url);
        if (error) manager->addTiledLayerError(*error);
    });
}

void Tiled2dMapVectorLayer::notifyStyleLoadingErrors() {
    std::unique_lock<std::recursive_mutex> lock(mapDescriptionMutex);
    if (isNotifyingStyleErrors) return;
    isNotifyingStyleErrors = true;
    // One publisher preserves update/removal order, including updates made by a listener.
    // Callers must release the style mutex before entering this method.
    while (!styleErrorNotifications.empty()) {
        auto notify = std::move(styleErrorNotifications.front());
        styleErrorNotifications.pop_front();
        lock.unlock();
        try {
            notify();
        } catch (...) {
            lock.lock();
            isNotifyingStyleErrors = false;
            throw;
        }
        lock.lock();
    }
    isNotifyingStyleErrors = false;
}

void Tiled2dMapVectorLayer::setErrorManager(const std::shared_ptr<ErrorManager> &manager) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    Tiled2dMapLayer::setErrorManager(manager);
}

void Tiled2dMapVectorLayer::didLoadStyleJson(const std::optional<TiledLayerError> &error) {
    if (error) {
        return;
    }

    decltype(this->pendingLocalDataSources) pendingLocalDataSources;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        if (!mapDescription) {
            return;
        }
        pendingLocalDataSources.swap(this->pendingLocalDataSources);
    }
    for (const auto &[sourceName, data] : pendingLocalDataSources) {
        if (const auto *geoJson = std::get_if<std::string>(&data)) reloadLocalDataSource(sourceName, *geoJson);
        else reloadLocalGeobufDataSource(sourceName, std::get<::djinni::DataRef>(data));
    }
}

std::optional<TiledLayerError> Tiled2dMapVectorLayer::loadStyleJson() {
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        // Parsing already succeeded; retry the unfinished setup with the same description.
        if (mapDescription) {
            setMapDescription(mapDescription);
            return std::nullopt;
        }
    }
    std::optional<TiledLayerError> error;
    if (remoteStyleJsonUrl) {
        error = loadStyleJsonRemotely();
        if (!error) return std::nullopt;
    }
    if (localDataProvider) {
        try {
            if (const auto json = localDataProvider->getStyleJson()) {
                auto localError = loadStyleJsonLocally(*json);
                if (!localError) return std::nullopt;
                if (!error) error = localError;
            }
        } catch (const std::exception &ex) {
            if (!error) error = TiledLayerError(LoaderStatus::ERROR_OTHER, ex.what(), layerName, layerName, false, std::nullopt);
        }
    }
    if (fallbackStyleJsonString) {
        auto localError = loadStyleJsonLocally(*fallbackStyleJsonString);
        if (!localError) return std::nullopt;
        if (!error) error = localError;
    }
    if (error) return error;
    return TiledLayerError(LoaderStatus::ERROR_OTHER, "No style JSON available", layerName, layerName, false, std::nullopt);
}

std::optional<TiledLayerError>
Tiled2dMapVectorLayer::applyStyleJsonResult(const Tiled2dMapVectorLayerParserResult &result, const std::string &url) {
    if (result.status != LoaderStatus::OK || !result.mapDescription) {
        return TiledLayerError(result.status == LoaderStatus::OK ? LoaderStatus::ERROR_OTHER : result.status,
                               result.errorCode, layerName, result.errorUrl.value_or(url), result.retryable, std::nullopt);
    }
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (isLoadingStyleJson && activeStyleLoadGeneration != styleLoadGeneration) return std::nullopt;
    metadata = result.metadata;
    setMapDescription(result.mapDescription);
    return std::nullopt;
}

std::optional<TiledLayerError> Tiled2dMapVectorLayer::loadStyleJsonRemotely() {
    if (!remoteStyleJsonUrl) return std::nullopt;
    return applyStyleJsonResult(Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromUrl(
        layerName, *remoteStyleJsonUrl, localDataProvider, loaders, stringTable, sourceUrlParams), *remoteStyleJsonUrl);
}

std::optional<TiledLayerError> Tiled2dMapVectorLayer::loadStyleJsonLocally(std::string styleJsonString) {
    return applyStyleJsonResult(Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        layerName, styleJsonString, localDataProvider, loaders, stringTable, sourceUrlParams), layerName);
}

std::shared_ptr<Tiled2dMapVectorLayerConfig>
Tiled2dMapVectorLayer::getLayerConfig(const std::shared_ptr<VectorMapSourceDescription> &source) {
    const auto mapInterface = this->mapInterface;
    if (!mapInterface) {
        return nullptr;
    }
    const std::optional<int32_t> crs = source->coordinateReferenceSystem;
    const auto zoomInfo = source->getEffectiveZoomInfo(mapInterface->is3d(), zoomInfoOverrides);
    auto applySourceOptions = [&source](const std::shared_ptr<Tiled2dMapVectorLayerConfig> &config) {
        config->setForceDrawPreviousLayers(source->forceDrawPreviousLayers.value_or(false));
        config->setCrossfadeDrawPreviousLayers(source->crossfadeDrawPreviousLayers.value_or(false));
        config->setHasRegionalAvailability(source->availabilityIndex || !source->availability.empty());
        return config;
    };
    if(!crs.has_value() || *crs == CoordinateSystemIdentifiers::EPSG3857()) {
        return applySourceOptions(std::make_shared<Epsg3857Tiled2dMapLayerConfig>(source->identifier, source->vectorUrl, source->bounds, zoomInfo, source->getZoomLevels()));
    } else if(*crs == CoordinateSystemIdentifiers::EPSG4326()){
        return applySourceOptions(std::make_shared<Epsg4326Tiled2dMapLayerConfig>(source->identifier, source->vectorUrl, source->bounds, zoomInfo, source->getZoomLevels()));
    } else if(*crs == CoordinateSystemIdentifiers::EPSG2056()){
        return applySourceOptions(std::static_pointer_cast<Tiled2dMapVectorLayerConfig>(std::make_shared<Epsg2056Tiled2dMapLayerConfig>(source->identifier, source->vectorUrl, source->bounds, zoomInfo, source->getZoomLevels())));
    } else if(*crs == CoordinateSystemIdentifiers::EPSG21781()){
        return applySourceOptions(std::make_shared<Epsg21781Tiled2dMapLayerConfig>(source->identifier, source->vectorUrl, source->bounds, zoomInfo, source->getZoomLevels()));
	}
	// layer will be ignored
    return nullptr;
}

std::shared_ptr<Tiled2dMapVectorLayerConfig>
Tiled2dMapVectorLayer::getGeoJSONLayerConfig(const std::string &sourceName, const std::shared_ptr<GeoJSONVTInterface> &source) {
	  const auto levels = Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(source->getMinZoom(), source->getMaxZoom());
    auto zoomInfo = Tiled2dMapZoomInfoOverridesHelper::apply(Tiled2dMapZoomInfo(1.0, 0, 0, false, true, false, true), zoomInfoOverrides);
   	return std::make_shared<Epsg3857Tiled2dMapLayerConfig>(sourceName, "", std::nullopt, zoomInfo, levels);
}

void Tiled2dMapVectorLayer::updateDepthRenderingRequirement() {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!mapInterface || !mapDescription) return;
    if (auto camera3d = std::dynamic_pointer_cast<MapCamera3d>(mapInterface->getCamera())) {
        const bool usesDepth = std::atomic_load(&sharedElevationProvider) || std::any_of(
            mapDescription->layers.begin(), mapDescription->layers.end(),
            [](const auto &description) { return description->requiresDepth(); });
        camera3d->setDepthRenderingRequired(this, usesDepth);
    }
}

void Tiled2dMapVectorLayer::setMapDescription(const std::shared_ptr<VectorMapDescription> &mapDescription) {
    if (!mapDescription) return;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        this->mapDescription = mapDescription;
        this->persistingSymbolPlacement = mapDescription->persistingSymbolPlacement;
        this->layerConfigs.clear();

        for (auto const &source: mapDescription->vectorSources) {
            layerConfigs[source->identifier] = getLayerConfig(source);
        }
        for (auto const &[source, geoJson]: mapDescription->geoJsonSources) {
            layerConfigs[source] = getGeoJSONLayerConfig(source, geoJson);
        }
    }

    // Reattachment can reuse initialized sources, so declare geometry depth even
    // when initializeVectorLayer takes its fast path.
    updateDepthRenderingRequirement();
    try {
        initializeVectorLayer();
        if (!noPendingStateUpdate.test_and_set()) {
            applyGlobalOrFeatureStateIfPossible(StateType::BOTH);
        }
    } catch (...) {
        setupReady = false;
        noPendingStateUpdate.clear();
        throw;
    }
}

void Tiled2dMapVectorLayer::initializeVectorLayer() {

    std::shared_ptr<VectorMapDescription> mapDescription;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        mapDescription = this->mapDescription;
    }

    if (sourcesInitialized && !setupReady) {
        finishVectorLayerInitialization();
        return;
    }

    if (setupReady) {
        // do nothing if the layer is already initialized

        Tiled2dMapLayer::onAdded(mapInterface, layerIndex);
        mapInterface->getTouchHandler()->insertListener(std::dynamic_pointer_cast<TouchInterface>(shared_from_this()), layerIndex);

        if (backgroundLayer) {
            backgroundLayer->onAdded(mapInterface, layerIndex);
        }

        if (!isResumed) {
            resume(true);
        }
        return;
    }

    auto mapInterface = this->mapInterface;
    if (!mapInterface) {
        return;
    }
    
    std::shared_ptr<Mailbox> selfMailbox = mailbox;
    if (!mailbox) {
        selfMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
    }

    //lock the mailbox so we are a safe actor
    std::lock_guard<std::recursive_mutex> mailboxLock(selfMailbox->receivingMutex);

    auto castedMe = std::static_pointer_cast<Tiled2dMapVectorLayer>(shared_from_this());
    auto selfActor = WeakActor<Tiled2dMapVectorLayer>(selfMailbox, castedMe);
    auto selfRasterActor = WeakActor<Tiled2dMapRasterSourceListener>(selfMailbox, castedMe);
    auto selfVectorActor = WeakActor<Tiled2dMapVectorSourceListener>(selfMailbox, castedMe);

    std::vector<WeakActor<Tiled2dMapSourceInterface>> sourceInterfaces;
    std::vector<Actor<Tiled2dMapRasterSource>> rasterSources;

    std::unordered_map<std::string, Actor<Tiled2dMapVectorSource>> vectorTileSources;

    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceTileDataManager>> sourceTileManagers;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceSymbolDataManager>> symbolSourceDataManagers;
    std::unordered_map<std::string, std::vector<WeakActor<Tiled2dMapVectorSourceDataManager>>> interactionDataManagers;

    std::unordered_map<std::string, std::unordered_set<std::string>> layersToDecode;

    std::unordered_set<std::string> symbolSources;

    // when the style defines a terrain referencing a raster-dem source (and the map is 3d),
    // the vector layer's content is draped onto the terrain height field fed by the dem source;
    // labels, collision and the camera sample the elevation provider on the CPU
    elevationProvider = nullptr;
    elevationSourceId = std::nullopt;
    std::shared_ptr<Tiled2dMapVectorLayerConfig> elevationLayerConfig;
    std::shared_ptr<RasterDemVectorMapSourceDescription> elevationSourceDescription;
    if (mapDescription->terrain && mapInterface->is3d()) {
        const auto demSourceIt = mapDescription->rasterDemSources.find(mapDescription->terrain->source);
        const auto demSource = demSourceIt != mapDescription->rasterDemSources.end() ? demSourceIt->second : nullptr;
        elevationSourceDescription = demSource;
        elevationLayerConfig = demSource ? getLayerConfig(demSource) : nullptr;
        if (elevationLayerConfig) {
            elevationSourceId = demSource->identifier;
            elevationCoordinateSystemIdentifier = elevationLayerConfig->getCoordinateSystemIdentifier();
            elevationProvider = std::make_shared<Tiled2dMapElevationProvider>(mapInterface->getCoordinateConverterHelper(),
                                                                              mapDescription->terrain->exaggeration,
                                                                              demSource->encoding);
        }
    }
    if (const auto terrain = std::atomic_load(&mapTerrain)) {
        terrain->setSource(this, MapTerrain::SourceKind::vectorStyle, layerIndex, elevationProvider,
                              elevationCoordinateSystemIdentifier,
                              terrainLayerOrderForMap(mapInterface, layerIndex));
        std::atomic_store(&heightField, terrain->heightField());
        std::atomic_store(&sharedElevationProvider, terrain->elevationProvider());
    }
    const auto selectionElevationProvider = elevationProvider ? elevationProvider : std::atomic_load(&sharedElevationProvider);
    const bool usesDisplacedTerrain = selectionElevationProvider != nullptr;

    updateDepthRenderingRequirement();

    for (auto const& layerDesc : mapDescription->layers)
    {
        switch (layerDesc->getType()) {
            case background: {
                // nothing
                break;
            }
            case raster: {
                auto rasterSourceDesc = std::dynamic_pointer_cast<RasterVectorLayerDescription>(layerDesc)->source;
                auto rasterSubLayerConfig = getLayerConfig(rasterSourceDesc);
                if (!rasterSubLayerConfig) continue;
                rasterSubLayerConfig->rasterTileSize = rasterSourceDesc->tileSize;
                rasterSubLayerConfig->rasterTileSizeZoomScale =
                    rasterSourceDesc->tileSizeZoomScale(zoomInfoOverrides && zoomInfoOverrides->zoomLevelScaleFactor.has_value());

                auto sourceMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
                auto sourceActor = Actor<Tiled2dMapRasterSource>(sourceMailbox,
                                                                 mapInterface->getMapConfig(),
                                                                 rasterSubLayerConfig,
                                                                 mapInterface->getCoordinateConverterHelper(),
                                                                 mapInterface->getScheduler(), loaders,
                                                                 selfRasterActor,
                                                                 mapInterface->getCamera()->getScreenDensityPpi(),
                                                                 layerName);
                sourceActor.unsafe()->setDisplacedTerrainTileSelectionEnabled(usesDisplacedTerrain);
                sourceActor.unsafe()->setTerrainElevationProvider(selectionElevationProvider);

                applySourceAvailability(rasterSourceDesc, mapInterface->getCoordinateConverterHelper(),
                                        rasterSubLayerConfig->getCoordinateSystemIdentifier(), sourceActor.unsafe());

                rasterSources.push_back(sourceActor);


                auto readyManagerMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
                auto readyManager = Actor<Tiled2dMapVectorReadyManager>(readyManagerMailbox, sourceActor.weakActor<Tiled2dMapSourceReadyInterface>());

                auto sourceDataManagerMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
                auto sourceManagerActor = Actor<Tiled2dMapVectorSourceRasterTileDataManager>(sourceDataManagerMailbox,
                                                                                             selfActor,
                                                                                             mapDescription,
                                                                                             rasterSubLayerConfig,
                                                                                             layerDesc,
                                                                                             sourceActor.weakActor<Tiled2dMapRasterSource>(),
                                                                                             readyManager,
                                                                                             featureStateManager,
                                                                                             mapInterface->getCamera()->getScreenDensityPpi() / 160.0);
                sourceManagerActor.unsafe()->setAlpha(alpha);
                sourceTileManagers[layerDesc->source] = sourceManagerActor.strongActor<Tiled2dMapVectorSourceTileDataManager>();
                sourceInterfaces.push_back(sourceActor.weakActor<Tiled2dMapSourceInterface>());
                interactionDataManagers[layerDesc->source].push_back(sourceManagerActor.weakActor<Tiled2dMapVectorSourceDataManager>());
                break;
            }
            case symbol: {
                symbolSources.insert(layerDesc->source);
            }
            case line:
            case polygon:
            case polygonExtrusion:
            case circle:
            case custom: {
                layersToDecode[layerDesc->source].insert(layerDesc->sourceLayer);
                break;
            }
        }
    }

    if (!symbolSources.empty()) {
        fontProviderManager = Actor<FontProviderManager>(
            std::make_shared<Mailbox>(mapInterface->getScheduler()), fontLoader,
            mapDescription->glyphsUrl, loaders, mapInterface->getGraphicsObjectFactory());
    }

    for (auto const &[source, layers]: layersToDecode) {


        auto layerConfig = layerConfigs[source];

        if (!layerConfig) {
            LogError << "Missing layer config for " << source <<= ", layer will be ignored.";
            continue;
        }

        auto sourceMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());

        Actor<Tiled2dMapVectorSource> vectorSource;
        auto geoJsonSourceIt = mapDescription->geoJsonSources.find(source);
        if (geoJsonSourceIt != mapDescription->geoJsonSources.end()) {
            auto geoJsonSource = Actor<Tiled2dVectorGeoJsonSource>(sourceMailbox,
                                                                   mapInterface->getCamera(),
                                                                   mapInterface->getMapConfig(),
                                                                   stringTable,
                                                                   layerConfig,
                                                                   mapInterface->getCoordinateConverterHelper(),
                                                                   mapInterface->getScheduler(),
                                                                   selfVectorActor,
                                                                   layers,
                                                                   source,
                                                                   mapInterface->getCamera()->getScreenDensityPpi(),
                                                                   mapDescription->geoJsonSources.at(source),
                                                                   layerName);
            vectorSource = geoJsonSource.strongActor<Tiled2dMapVectorSource>();

            geoJsonSourceIt->second->setDelegate(geoJsonSource.weakActor<GeoJSONTileDelegate>());

        } else {
            vectorSource = Actor<Tiled2dMapVectorSource>(sourceMailbox,
                                                              mapInterface->getMapConfig(),
                                                              stringTable,
                                                              layerConfig,
                                                              mapInterface->getCoordinateConverterHelper(),
                                                              mapInterface->getScheduler(),
                                                              loaders,
                                                              selfVectorActor,
                                                              layers,
                                                              source,
                                                              mapInterface->getCamera()->getScreenDensityPpi(),
                                                              layerName);
        }
        vectorSource.unsafe()->setDisplacedTerrainTileSelectionEnabled(usesDisplacedTerrain);
        vectorSource.unsafe()->setTerrainElevationProvider(selectionElevationProvider);

        for (const auto &sourceDesc : mapDescription->vectorSources) {
            if (sourceDesc->identifier == source) {
                applySourceAvailability(sourceDesc, mapInterface->getCoordinateConverterHelper(),
                                        layerConfig->getCoordinateSystemIdentifier(), vectorSource.unsafe());
                break;
            }
        }

        vectorTileSources[source] = vectorSource;
        sourceInterfaces.push_back(vectorSource.weakActor<Tiled2dMapSourceInterface>());

        auto readyManagerMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
        auto readyManager = Actor<Tiled2dMapVectorReadyManager>(readyManagerMailbox, vectorSource.weakActor<Tiled2dMapSourceReadyInterface>());

        auto sourceDataManagerMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
        auto sourceManagerActor = Actor<Tiled2dMapVectorSourceVectorTileDataManager>(sourceDataManagerMailbox,
                                                                                     selfActor,
                                                                                     mapDescription,
                                                                                     layerConfig,
                                                                                     source,
                                                                                     vectorSource.weakActor<Tiled2dMapVectorSource>(),
                                                                                     readyManager,
                                                                                     featureStateManager);
        sourceManagerActor.unsafe()->setAlpha(alpha);
        sourceTileManagers[source] = sourceManagerActor.strongActor<Tiled2dMapVectorSourceTileDataManager>();
        interactionDataManagers[source].push_back(sourceManagerActor.weakActor<Tiled2dMapVectorSourceDataManager>());

        if (symbolSources.count(source) != 0) {
            auto symbolSourceDataManagerMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
            auto actor = Actor<Tiled2dMapVectorSourceSymbolDataManager>(symbolSourceDataManagerMailbox,
                                                                        selfActor,
                                                                        mapDescription,
                                                                        layerConfig,
                                                                        source,
                                                                        fontProviderManager,
                                                                        vectorSource.weakActor<Tiled2dMapVectorSource>(),
                                                                        featureStateManager,
                                                                        symbolDelegate);
            actor.unsafe()->setAlpha(alpha);
            actor.unsafe()->enableAnimations(animationsEnabled);
            symbolSourceDataManagers[source] = actor;
            interactionDataManagers[source].push_back(actor.weakActor<Tiled2dMapVectorSourceDataManager>());
        }
    }

    if (elevationProvider && elevationLayerConfig) {
        auto sourceMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
        // The DEM source prepares each tile's CPU grid at load time.
        auto demSource = std::make_shared<Tiled2dMapRasterDemSource>(mapInterface->getMapConfig(),
                                                                     elevationLayerConfig,
                                                                     mapInterface->getCoordinateConverterHelper(),
                                                                     mapInterface->getScheduler(), loaders,
                                                                     selfRasterActor,
                                                                     mapInterface->getCamera()->getScreenDensityPpi(),
                                                                     layerName,
                                                                     elevationProvider->decodeFactors(),
                                                                     elevationProvider->decodeShift(),
                                                                     mapInterface->getGraphicsObjectFactory());
        auto sourceActor = Actor<Tiled2dMapRasterSource>(sourceMailbox, std::static_pointer_cast<Tiled2dMapRasterSource>(demSource));
        sourceActor.unsafe()->setDisplacedTerrainTileSelectionEnabled(usesDisplacedTerrain);
        sourceActor.unsafe()->setTerrainElevationProvider(selectionElevationProvider);
        applySourceAvailability(elevationSourceDescription, mapInterface->getCoordinateConverterHelper(),
                                elevationLayerConfig->getCoordinateSystemIdentifier(), sourceActor.unsafe());
        elevationSource = sourceActor.weakActor<Tiled2dMapRasterSource>();
        rasterSources.push_back(sourceActor);
        sourceInterfaces.push_back(sourceActor.weakActor<Tiled2dMapSourceInterface>());

    }
    // Every vector layer consumes the selected map terrain, including styles without their own
    // terrain source. Only the source above is conditional on this style declaring terrain.
    for (const auto &[source, manager] : sourceTileManagers) {
        manager.unsafe()->setElevationProvider(std::atomic_load(&sharedElevationProvider));
        manager.unsafe()->setTerrainHeightField(std::atomic_load(&heightField));
    }
    for (const auto &[source, manager] : symbolSourceDataManagers) {
        manager.unsafe()->setElevationProvider(std::atomic_load(&sharedElevationProvider));
    }

    std::unordered_map<std::string, WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> weakSymbolSourceDataManagers;
    for (const auto &sourceTileManager : symbolSourceDataManagers) {
        weakSymbolSourceDataManagers[sourceTileManager.first] = sourceTileManager.second.weakActor<Tiled2dMapVectorSourceSymbolDataManager>();
    }

    if(!weakSymbolSourceDataManagers.empty()) {
        auto collisionManagerMailbox = std::make_shared<Mailbox>(mapInterface->getScheduler());
        collisionManager.emplaceObject(collisionManagerMailbox, weakSymbolSourceDataManagers, mapDescription);
    }

    interactionManager = std::make_unique<Tiled2dMapVectorInteractionManager>(interactionDataManagers, mapDescription);

    {
        // guarded so reloadDataSource/applyGlobalOrFeatureStateIfPossible (called from public API
        // methods, possibly on another thread) never read these while they're being populated here
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        this->rasterTileSources = rasterSources;
        this->vectorTileSources = vectorTileSources;
        this->symbolSourceDataManagers = symbolSourceDataManagers;
        this->sourceDataManagers = sourceTileManagers;
        sourcesInitialized = true;
    }

    setSourceInterfaces(sourceInterfaces);
    finishVectorLayerInitialization();
}

void Tiled2dMapVectorLayer::finishVectorLayerInitialization() {
    const auto mapInterface = this->mapInterface;
    if (!mapInterface || layerIndex < 0) return;

    if(strongSelectionDelegate) {
        setSelectionDelegate(strongSelectionDelegate);
    } else if (auto ptr = selectionDelegate.lock()) {
        setSelectionDelegate(selectionDelegate);
    }

    
#ifdef DEBUG
    bool use3xSprites = true;
    if (mapDescription->use3xSprites.has_value()) {
        use3xSprites = mapDescription->use3xSprites.value();
    }
#else
    bool use3xSprites = mapDescription->use3xSprites.value_or(false);
#endif
    
    // Foreground terrain can strongly magnify patterns even on a low-DPI display.
    // Only prefer 3x when the style explicitly declares that atlas available;
    // preserve the existing debug probe and opt-out behavior for other styles.
    const bool preferHighestResolution = mapInterface->is3d() && mapDescription->use3xSprites.value_or(false);
    const auto scale = SpriteData::preferredAtlasScale(
        mapInterface->getCamera()->getScreenDensityPpi(), use3xSprites, preferHighestResolution);
    
    for(const auto &spriteSource : mapDescription->sprites) {
        loadSpriteData(spriteSource, scale);
    }

    auto backgroundLayerDesc = std::find_if(mapDescription->layers.begin(), mapDescription->layers.end(), [](auto const &layer){
        return layer->getType() == VectorLayerType::background;
    });
    if (backgroundLayerDesc != mapDescription->layers.end()) {
        backgroundLayer = std::make_shared<Tiled2dMapVectorBackgroundSubLayer>(std::static_pointer_cast<BackgroundVectorLayerDescription>(*backgroundLayerDesc), featureStateManager, std::atomic_load(&sharedElevationProvider), std::atomic_load(&heightField));
        std::weak_ptr<Tiled2dMapVectorLayer> weakSelfForBackground = std::static_pointer_cast<Tiled2dMapVectorLayer>(shared_from_this());
        backgroundLayer->setRenderPassesChangedCallback([weakSelfForBackground] {
            if (auto self = weakSelfForBackground.lock()) {
                const bool active = self->backgroundLayer && self->backgroundLayer->hasTerrainBackground();
                if (self->terrainBackgroundActive != active) {
                    self->terrainBackgroundActive = active;
                    self->onHeightFieldReferenceChanged();
                }
                self->pregenerateRenderPasses();
            }
        });
        // TODO: support multi sprite in background layer
        auto defaultSpriteIt = sprites.find("default");
        if (defaultSpriteIt != sprites.end()) {
            auto &[spriteData, spriteTexture] = defaultSpriteIt->second;
            backgroundLayer->setSprites(spriteData, spriteTexture);
        }
        backgroundLayer->onAdded(mapInterface, layerIndex);
        terrainBackgroundActive = backgroundLayer->hasTerrainBackground();
    }

    // Do not start tile callbacks until the potentially throwing setup above has succeeded.
    Tiled2dMapLayer::onAdded(mapInterface, layerIndex);
    mapInterface->getTouchHandler()->insertListener(std::dynamic_pointer_cast<TouchInterface>(shared_from_this()), layerIndex);
    for (const auto &[source, manager] : sourceDataManagers) {
        manager.message(MFN(&Tiled2dMapVectorSourceTileDataManager::onAdded), mapInterface);
    }
    for (const auto &[source, manager] : symbolSourceDataManagers) {
        manager.message(MFN(&Tiled2dMapVectorSourceTileDataManager::onAdded), mapInterface);
    }

    if (isResumed) {
        for (const auto &[source, vectorTileSource] : vectorTileSources) {
            vectorTileSource.message(MFN(&Tiled2dMapVectorSource::resume));
        }

        for (const auto &rasterSource : rasterTileSources) {
            rasterSource.message(MFN(&Tiled2dMapRasterSource::resume));
        }
    }

    pregenerateRenderPasses();

    {
        std::unique_lock<std::mutex> lock(setupMutex);
        setupReady = true;
    }
    setupCV.notify_all();

    // Style loading may finish on IO. Rebind and replay already loaded DEM tiles after all
    // managers, the background and their first render passes have been published.
    if (const auto scheduler = mapInterface->getScheduler()) {
        std::weak_ptr<Tiled2dMapVectorLayer> weakSelf = std::static_pointer_cast<Tiled2dMapVectorLayer>(shared_from_this());
        scheduler->addTask(std::make_shared<LambdaTask>(
            TaskConfig("Tiled2dMapVectorLayer_bindMapTerrain", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [weakSelf] {
                if (auto self = weakSelf.lock()) {
                    self->onMapTerrainChanged();
                    if (const auto terrain = std::atomic_load(&self->mapTerrain)) {
                        self->onMapTerrainTilesUpdated(terrain->currentTiles());
                    }
                }
            }));
    }
}

void Tiled2dMapVectorLayer::reloadDataSource(const std::string &sourceName) {

    Actor<Tiled2dMapVectorSource> source;
    std::shared_ptr<GeoJSONVTInterface> geoSource = nullptr;

    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        if (!mapDescription) return;
        source = vectorTileSources[sourceName];
        geoSource = mapDescription->geoJsonSources[sourceName];
    }

    if (source && geoSource) {
        source.syncAccess([&,geoSource](const auto &source) {

            geoSource->reload(loaders);
            auto promise = std::make_shared<::djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
            geoSource->waitIfNotLoaded(promise);
            promise->getFuture().wait();

            source->reloadTiles();
        });
    }

}

void Tiled2dMapVectorLayer::reloadLocalDataSource(const std::string &sourceName, const std::string &geoJson) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!mapDescription) {
        pendingLocalDataSources[sourceName] = geoJson;
        return;
    }
    const auto source = mapDescription->geoJsonSources.find(sourceName);
    if (source == mapDescription->geoJsonSources.end() || !source->second) return;
    try {
        reloadLocalGeometry(sourceName, GeoJsonParser::getGeoJsonFromString(geoJson, *stringTable));
    } catch (const nlohmann::json::exception &) {
        return;
    }
}

void Tiled2dMapVectorLayer::reloadLocalGeobufDataSource(const std::string &sourceName, const ::djinni::DataRef &data) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!mapDescription) {
        pendingLocalDataSources[sourceName] = data;
        return;
    }
    const auto source = mapDescription->geoJsonSources.find(sourceName);
    if (source == mapDescription->geoJsonSources.end() || !source->second) return;
    try {
        const auto bytes = std::as_bytes(std::span{data.buf(), data.len()});
        reloadLocalGeometry(sourceName, GeobufParser::getGeoJson(bytes, *stringTable));
    } catch (const std::exception &ex) {
        LogError << "Unable to reload Geobuf source: " <<= ex.what();
    }
}

void Tiled2dMapVectorLayer::reloadLocalGeometry(const std::string &sourceName, const std::shared_ptr<GeoJson> &geoJson) {
    mapDescription->geoJsonSources.at(sourceName)->reload(geoJson);
    auto sourceIt = vectorTileSources.find(sourceName);
    if (sourceIt != vectorTileSources.end()) {
        sourceIt->second.syncAccess([](const auto &source) {
            source->reloadTiles();
        });
    }

    prevCollisionStillValid.store(false);
    tilesStillValid.store(false);

    if (mapInterface) {
        mapInterface->invalidate();
    }
}

std::shared_ptr<::LayerInterface> Tiled2dMapVectorLayer::asLayerInterface() {
    return shared_from_this();
}

void Tiled2dMapVectorLayer::update() {
    if (isHidden) {
        return;
    }
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return;
    }
    std::vector<std::shared_ptr<RasterRenderingInterface>> renderings;
    {
        std::lock_guard<std::mutex> lock(rasterRenderingMutex);
        for (const auto &[_, rendering] : rasterRenderings) renderings.push_back(rendering);
    }
    for (const auto &rendering : renderings) rendering->update(mapInterface);
    if (backgroundLayer) {
        backgroundLayer->update();
    }
    if (!setupReady) {
        // initializeVectorLayer() is still populating sourceDataManagers/symbolSourceDataManagers
        // on another thread; nothing to update yet
        return;
    }

    double newZoom = camera->getZoom();
    auto now = DateHelper::currentTimeMillis();
    applyPendingFeatureStates();
    bool newIsAnimating = false;
    // 3D symbol instances store sizes in clip units, so a resized viewport must refresh them right away.
    const Vec2I currentViewportSize = renderingContext ? renderingContext->getViewportSize() : lastDataManagerViewportSize;
    const bool viewportChanged = currentViewportSize.x != lastDataManagerViewportSize.x ||
                                 currentViewportSize.y != lastDataManagerViewportSize.y;
    lastDataManagerViewportSize = currentViewportSize;
    const bool updateSymbolTiles = std::abs(newZoom-lastDataManagerZoom) / std::max(newZoom, 1.0) > 0.001 ||
                                   now - lastDataManagerUpdate > 1000 || isAnimating || !tilesStillValid.load() ||
                                   viewportChanged;
    bool symbolTileHandoffNeeded = false;
    for (const auto &[source, manager] : symbolSourceDataManagers) {
        newIsAnimating |= manager.syncAccess([&](const auto &manager) {
            const bool animating = manager->update(now, updateSymbolTiles);
            symbolTileHandoffNeeded |= manager->hasPendingSymbolTileHandoff();
            return animating;
        });
    }
    bool newTilesRequireInvalidate = false;
    bool tilesChanged = !tilesStillValid.exchange(true);
    bool readyStateMayHaveChanged = tilesChanged;
    double zoomChange = std::abs(newZoom-lastDataManagerZoom) / std::max(newZoom, 1.0);
    double timeDiff = now - lastDataManagerUpdate;
    bool is3d = mapInterface->is3d();
    const bool terrainDepthActive = is3d && std::atomic_load(&sharedElevationProvider) != nullptr;
    const auto cameraInterface = mapInterface->getCamera()->asCameraInterface();
    const auto origin = cameraInterface->getOrigin();
    const auto logarithmicDepthSettings = cameraInterface->getLogarithmicDepthSettings();

    if (zoomChange > 0.001 || isAnimating || tilesRequireInvalidate || tilesChanged) {
        for (const auto &[source, sourceDataManager]: sourceDataManagers) {
            bool sourceNeedsRenderFrame = sourceDataManager.syncAccess([](const auto &manager) {
                return manager->update();
            });
            newTilesRequireInvalidate |= sourceNeedsRenderFrame;
        }
    }
    tilesRequireInvalidate = newTilesRequireInvalidate;
    if (animationsEnabled && tilesRequireInvalidate) {
        mapInterface->invalidate();
    }

    if (collisionManager) {
        const bool refreshSymbolData = zoomChange > 0.001 || timeDiff > 1000 || isAnimating || tilesChanged || viewportChanged;
        if (refreshSymbolData || terrainDepthActive || symbolTileHandoffNeeded) {
            if (refreshSymbolData) {
                lastDataManagerUpdate = now;
                lastDataManagerZoom = newZoom;
            }

            Vec2I viewportSize = renderingContext->getViewportSize();
            float viewportRotation = camera->getRotation();
            std::optional<std::vector<double>> vpMatrix = camera->getLastVpMatrixD();
            if (!vpMatrix) return;
            isAnimating = newIsAnimating;
            if (now - lastCollitionCheck > 1000 || tilesChanged || zoomChange > 0.001 || terrainDepthActive || symbolTileHandoffNeeded ||
                viewportChanged) {
                lastCollitionCheck = now;
                const bool collisionWasInvalid = !prevCollisionStillValid.exchange(true);
                const bool enforceUpdate = collisionWasInvalid || symbolTileHandoffNeeded;
                readyStateMayHaveChanged |= enforceUpdate;
                // absolute camera position for the globe horizon test (getLastCameraPosition is origin-relative)
                const auto lastCameraPosition = camera->getLastCameraPosition();
                const Vec3D cameraPosition = lastCameraPosition
                                                 ? Vec3D(lastCameraPosition->x + origin.x, lastCameraPosition->y + origin.y,
                                                         lastCameraPosition->z + origin.z)
                                                 : Vec3D(0.0, 0.0, 0.0);
                // CPU depth snapshot of the terrain (captured by the renderer before the symbol
                // passes); anchors behind terrain are dropped from collision and hidden. The
                // DataRef must outlive the synchronous collision pass below.
                const float *depthBuffer = nullptr;
                Vec2I depthBufferSize(0, 0);
                std::optional<::djinni::DataRef> depthSnapshot;
                if (terrainDepthActive) {
                    auto data = renderingContext->getDepthSnapshotData();
                    const Vec2I snapshotSize = renderingContext->getDepthSnapshotSize();
                    if (snapshotSize.x > 0 && snapshotSize.y > 0 &&
                        data.len() >= (size_t)snapshotSize.x * (size_t)snapshotSize.y * sizeof(float)) {
                        depthSnapshot = std::move(data);
                        depthBuffer = reinterpret_cast<const float *>(depthSnapshot->buf());
                        depthBufferSize = snapshotSize;
                    }
                }
                const bool placementChanged = collisionManager.syncAccess(
                        [&vpMatrix, &viewportSize, viewportRotation, enforceUpdate, persistingPlacement = this->persistingSymbolPlacement, is3d, origin, &cameraPosition, depthBuffer, &depthBufferSize, &logarithmicDepthSettings](
                                const auto &manager) {
                            return manager->collisionDetection(*vpMatrix, viewportSize, viewportRotation, enforceUpdate,
                                                               persistingPlacement, is3d, origin, cameraPosition, depthBuffer,
                                                               depthBufferSize, logarithmicDepthSettings);
                        });
                lastSymbolPlacementVpMatrix = cameraInterface->getVpMatrix();
                lastSymbolPlacementViewportSize = viewportSize;
                isAnimating = newIsAnimating || placementChanged;
                readyStateMayHaveChanged |= placementChanged;
            }
        }
    }
    if (readyStateMayHaveChanged) updateReadyStateListenerIfNeeded();
}

std::vector<std::shared_ptr<::RenderPassInterface>> Tiled2dMapVectorLayer::buildRenderPasses() {
    if (isHidden) {
        return {};
    }

    if (setupReady) {
        // Managers publish back into this layer, so flush them before taking renderPassMutex.
        for (const auto &[_, manager] : sourceDataManagers) {
            if (manager.unsafe()->hasPendingRenderPasses()) {
                manager.syncAccess([](const auto &manager) { manager->flushRenderPasses(); });
            }
        }
    }

    std::unique_lock<std::recursive_mutex> lock(renderPassMutex);
    if (!renderPassesDirty) return currentRenderPasses;

    pregenerateRenderPasses();
    auto passes = currentRenderPasses;
    lock.unlock();
    updateReadyStateListenerIfNeeded();
    return passes;
}

void Tiled2dMapVectorLayer::onMapTerrainChanged() {
    if (!terrainConsumerActive || !setupReady) return;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceTileDataManager>> managers;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceSymbolDataManager>> symbols;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSource>> vectorSources;
    std::vector<Actor<Tiled2dMapRasterSource>> rasterSources;
    std::shared_ptr<Tiled2dMapVectorBackgroundSubLayer> background;
    std::shared_ptr<Tiled2dMapElevationProvider> provider;
    std::shared_ptr<TerrainHeightField> field;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        const auto terrain = std::atomic_load(&mapTerrain);
        if (!terrainConsumerActive || !terrain) return;
        field = terrain->heightField();
        provider = terrain->elevationProvider();
        std::atomic_store(&heightField, field);
        std::atomic_store(&sharedElevationProvider, provider);
        managers = sourceDataManagers;
        symbols = symbolSourceDataManagers;
        vectorSources = vectorTileSources;
        rasterSources = rasterTileSources;
        background = backgroundLayer;
    }
    for (const auto &[source, manager] : managers) {
        manager.syncAccess([provider, field](const auto &dataManager) {
            dataManager->setElevationProvider(provider);
            dataManager->setTerrainHeightField(field);
            dataManager->onTerrainDisplacementChanged();
        });
    }
    for (const auto &[source, manager] : symbols) {
        manager.syncAccess([provider](const auto &dataManager) {
            dataManager->setElevationProvider(provider);
            dataManager->onElevationTilesUpdated();
        });
    }
    for (const auto &[source, vectorSource] : vectorSources) {
        vectorSource.message(MFN(&Tiled2dMapVectorSource::setDisplacedTerrainTileSelectionEnabled), provider != nullptr);
        vectorSource.message(MFN(&Tiled2dMapVectorSource::setTerrainElevationProvider), provider);
    }
    for (const auto &rasterSource : rasterSources) {
        rasterSource.message(MFN(&Tiled2dMapRasterSource::setDisplacedTerrainTileSelectionEnabled), provider != nullptr);
        rasterSource.message(MFN(&Tiled2dMapRasterSource::setTerrainElevationProvider), provider);
    }
    if (background) {
        background->setTerrain(provider, field);
        terrainBackgroundActive = background->hasTerrainBackground();
    }
    updateDepthRenderingRequirement();
    onHeightFieldReferenceChanged();
    prevCollisionStillValid.store(false);
    if (setupReady) pregenerateRenderPasses();
    if (mapInterface) mapInterface->invalidate();
}

void Tiled2dMapVectorLayer::onMapTerrainTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
    if (!terrainConsumerActive || !setupReady) return;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceSymbolDataManager>> symbols;
    std::shared_ptr<Tiled2dMapVectorBackgroundSubLayer> background;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        if (!terrainConsumerActive) return;
        symbols = symbolSourceDataManagers;
        background = backgroundLayer;
    }
    if (background) background->onElevationTilesUpdated(tiles);
    for (const auto &[source, manager] : symbols) {
        manager.message(MailboxDuplicationStrategy::replaceNewest,
                        MFN(&Tiled2dMapVectorSourceSymbolDataManager::onElevationTilesUpdated));
    }
    // Terrain depth and point-label elevation may change at a fixed camera position.
    // Force a placement pass even if the previous depth snapshot has not changed yet;
    // the snapshot comparison will trigger another pass once the new frame is captured.
    prevCollisionStillValid.store(false);
    if (mapInterface) mapInterface->invalidate();
}

void Tiled2dMapVectorLayer::onHeightFieldReferenceChanged() {
    // the field gained content or changed its finest resolution: every draped tile re-resolves
    // whether it follows the field
    if (!terrainConsumerActive || !setupReady) return;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceTileDataManager>> managers;
    std::shared_ptr<Tiled2dMapVectorBackgroundSubLayer> background;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        if (!terrainConsumerActive) return;
        managers = sourceDataManagers;
        background = backgroundLayer;
    }
    if (background) background->onElevationReferenceChanged();
    for (const auto &[source, manager] : managers) {
        manager.message(MailboxDuplicationStrategy::replaceNewest,
                        MFN(&Tiled2dMapVectorSourceTileDataManager::onTerrainDisplacementChanged));
    }
}

void Tiled2dMapVectorLayer::onRenderPassUpdate(const std::string &source, bool isSymbol,
                                               const std::vector<std::shared_ptr<TileRenderDescription>> &renderDescription,
                                               std::unordered_set<Tiled2dMapTileInfo> readyTiles) {
    std::lock_guard<std::recursive_mutex> lock(renderPassMutex);
    if (isSymbol) {
        sourceRenderDescriptionMap[source].symbolRenderDescriptions = renderDescription;
    } else {
        sourceRenderDescriptionMap[source].renderDescriptions = renderDescription;
        sourceRenderDescriptionMap[source].readyTiles = std::move(readyTiles);
    }
    renderPassesDirty = true;
    prevCollisionStillValid.store(false);
    // A source manager can call us while holding its mailbox. Query readiness on
    // the next map update, after that mailbox has been released.
    invalidateTilesState();
}

bool Tiled2dMapVectorLayer::isCoveredByReadyTiles(const Tiled2dMapTileInfo &tile,
                                                  const std::unordered_set<Tiled2dMapTileInfo> &readyTiles) {
    if (readyTiles.count(tile) > 0) {
        return true;
    }

    // Mask sources can use a different zoom level than their raster target. The target tile is
    // renderable only once currently ready mask-source tiles cover the whole target bounds.
    const int32_t systemIdentifier = tile.bounds.topLeft.systemIdentifier;

    std::vector<TileCoverageRect> uncovered {coverageRect(tile)};
    for (const auto &readyTile : readyTiles) {
        if (readyTile.bounds.topLeft.systemIdentifier != systemIdentifier) {
            continue;
        }

        std::vector<TileCoverageRect> nextUncovered;
        const auto readyRect = coverageRect(readyTile);
        for (const auto &uncoveredRect : uncovered) {
            auto remainingRects = subtractRect(uncoveredRect, readyRect);
            nextUncovered.insert(nextUncovered.end(), remainingRects.begin(), remainingRects.end());
        }

        uncovered = std::move(nextUncovered);
        if (uncovered.empty()) {
            return true;
        }
    }

    return false;
}

bool Tiled2dMapVectorLayer::hasSatisfiedMaskDependency(const std::shared_ptr<TileRenderDescription> &description) const {
    if (!description->maskSource) {
        return true;
    }

    const auto sourceIt = sourceRenderDescriptionMap.find(*description->maskSource);
    if (sourceIt == sourceRenderDescriptionMap.end()) {
        return false;
    }

    return isCoveredByReadyTiles(description->tileInfo, sourceIt->second.readyTiles);
}

std::vector<std::shared_ptr<::RenderObjectInterface>> Tiled2dMapVectorLayer::getRasterMaskRenderObjects(
        const std::unordered_map<std::string, std::vector<std::shared_ptr<TileRenderDescription>>> &rasterMaskRenderDescriptions,
        const std::string &maskLayerIdentifier) {
    std::vector<std::shared_ptr<::RenderObjectInterface>> maskRenderObjects;
    const auto maskDescriptionsIt = rasterMaskRenderDescriptions.find(maskLayerIdentifier);
    if (maskDescriptionsIt == rasterMaskRenderDescriptions.end()) {
        return maskRenderObjects;
    }

    for (const auto &maskDescription : maskDescriptionsIt->second) {
        for (const auto &renderObject : maskDescription->renderObjects) {
            if (!renderObject->isHidden()) {
                maskRenderObjects.push_back(renderObject);
            }
        }
    }
    return maskRenderObjects;
}

RenderPass *Tiled2dMapVectorLayer::addRenderPass(std::vector<std::shared_ptr<RenderPassInterface>> &passes,
                                                const RenderPassConfig &config,
                                                const std::vector<std::shared_ptr<::RenderObjectInterface>> &renderObjects,
                                                const std::shared_ptr<MaskingObjectInterface> &maskingObject,
                                                const RenderPassStencilOptions &stencilOptions) {
    auto pass = std::make_shared<RenderPass>(config, renderObjects, maskingObject);
    pass->setStencilOptions(stencilOptions);
    passes.emplace_back(pass);
    return pass.get();
}

void Tiled2dMapVectorLayer::flushRenderObjects(std::vector<std::shared_ptr<RenderPassInterface>> &passes,
                                               std::vector<std::shared_ptr<::RenderObjectInterface>> &renderObjects,
                                               std::shared_ptr<MaskingObjectInterface> &lastMask,
                                               int32_t &lastRenderPassIndex,
                                               RenderPassStencilOptions &lastStencilOptions,
                                               const std::shared_ptr<RenderTargetInterface> &renderTarget) {
    if (renderObjects.empty()) {
        return;
    }

    addRenderPass(passes, RenderPassConfig(lastRenderPassIndex, false, renderTarget, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
                  renderObjects, lastMask, lastStencilOptions);
    renderObjects.clear();
    lastMask = nullptr;
    lastRenderPassIndex = 0;
    lastStencilOptions = RenderPassStencilOptions();
}

void Tiled2dMapVectorLayer::pregenerateRenderPasses() {
    std::lock_guard<std::recursive_mutex> lock(renderPassMutex);
    thread_local std::vector<std::shared_ptr<RenderPassInterface>> newPasses;
    newPasses.clear();

    if (backgroundLayer) {
        auto backgroundLayerPasses = backgroundLayer->buildRenderPasses();
        newPasses.insert(newPasses.end(), backgroundLayerPasses.begin(), backgroundLayerPasses.end());
    }

    std::unordered_map<std::string, std::vector<std::shared_ptr<TileRenderDescription>>> rasterMaskRenderDescriptions;
    std::vector<std::shared_ptr<TileRenderDescription>> orderedRenderDescriptions;
    std::unordered_set<RenderObjectInterface *> symbolRenderObjects;
    for (const auto &[source, indexPasses] : sourceRenderDescriptionMap) {
        for (const auto &description : indexPasses.renderDescriptions) {
            if (description->isRasterMask) {
                rasterMaskRenderDescriptions[description->layerIdentifier].push_back(description);
                continue;
            }
            // A raster tile masked "outside" a vector layer (hillshading cut out over oceans) is drawn as
            // soon as its own tile is ready: the ready mask-source tiles clip it where they exist, and the
            // rest shows uncut until they arrive. Waiting for full coverage left the terrain white after
            // every move, since the coarse fallback parents needed the vector pyramid of their whole area.
            // An "inside" mask (ocean imagery) still waits: without its mask it would cover everything.
            if (description->maskLayerIdentifier || description->maskInverseRead || hasSatisfiedMaskDependency(description)) {
                orderedRenderDescriptions.push_back(description);
            }
        }
        orderedRenderDescriptions.insert(orderedRenderDescriptions.end(), indexPasses.symbolRenderDescriptions.begin(), indexPasses.symbolRenderDescriptions.end());
        for (const auto &description : indexPasses.symbolRenderDescriptions) {
            for (const auto &renderObject : description->renderObjects) {
                symbolRenderObjects.insert(renderObject.get());
            }
        }
    }

    // Within a style layer the tiles are ordered coarse to fine, then by position. Draped raster tiles
    // over a terrain-depth background carry no stencil mask and write no depth, so where tiles overlap
    // (parent and child, the tile overlap, the band below a silhouette) the last drawn wins: the order
    // must be deterministic, or every change of the tile set reshuffles it and the overlaps flicker.
    std::sort(orderedRenderDescriptions.begin(), orderedRenderDescriptions.end(), [](const auto &lhs, const auto &rhs) {
        if (lhs->renderIndex != rhs->renderIndex) {
            return lhs->renderIndex < rhs->renderIndex;
        }
        const auto &lt = lhs->tileInfo;
        const auto &rt = rhs->tileInfo;
        if (lt.zoomIdentifier != rt.zoomIdentifier) {
            return lt.zoomIdentifier < rt.zoomIdentifier;
        }
        if (lt.x != rt.x) {
            return lt.x < rt.x;
        }
        if (lt.y != rt.y) {
            return lt.y < rt.y;
        }
        return lt.t < rt.t;
    });

    // optimize rendering order
    // Advance to the end of each run, not by one: the run is uniform in both properties the scan
    // tests, so re-scanning from every element inside it re-sorts the same shrinking range over and
    // over. That is O(n^2 log n) of work for an output the first sort already produced.
    for(auto it = orderedRenderDescriptions.begin(); it != orderedRenderDescriptions.end();) {
        // Keep coverage passes in style and tile order. Reordering them by tile
        // mask would interleave style layers and break their stencil scopes.
        if ((*it)->coverage) {
            ++it;
            continue;
        }
        // find patches with same source
        auto endIt = it;
        while (endIt != orderedRenderDescriptions.end() && !(*endIt)->coverage && (*it)->sourceHash == (*endIt)->sourceHash && ((*it)->maskingObject == nullptr) == ((*endIt)->maskingObject == nullptr)) {
            endIt++;
        }
        // objects can be safely grouped by masking object as masks must be mutually exclusive from same source
        std::stable_sort(it, endIt, [](const auto &lhs, const auto &rhs) {
            if (lhs->maskingObject == rhs->maskingObject) {
                return lhs->renderIndex < rhs->renderIndex;
            }
            return lhs->maskingObject < rhs->maskingObject;
        });
        // endIt always advanced at least once (the scan starts by comparing *it with itself), so
        // this strictly progresses.
        it = endIt;
    }

    std::vector<std::shared_ptr<::RenderObjectInterface>> renderObjects;
    std::shared_ptr<MaskingObjectInterface> lastMask = nullptr;
    int32_t lastRenderPassIndex = 0;
    RenderPassStencilOptions lastStencilOptions;
    bool lastWasSymbol = false;
    const bool hasElevation = std::atomic_load(&sharedElevationProvider) != nullptr;
    RenderPass *lastRasterRead = nullptr;
    std::vector<std::shared_ptr<RenderObjectInterface>> lastVectorMaskObjects;

    for (auto descriptionIt = orderedRenderDescriptions.begin(); descriptionIt != orderedRenderDescriptions.end();) {
        const auto &description = *descriptionIt;
        if (description->renderObjects.empty()) {
            ++descriptionIt;
            continue;
        }
        if (description->maskLayerIdentifier) {
            flushRenderObjects(newPasses, renderObjects, lastMask, lastRenderPassIndex, lastStencilOptions, renderTarget);

            const auto groupBegin = descriptionIt;
            const auto &maskIdentifier = *description->maskLayerIdentifier;
            const RenderPassConfig config(description->renderPassIndex, false, renderTarget,
                                          StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none);
            while (descriptionIt != orderedRenderDescriptions.end() &&
                   (*descriptionIt)->maskLayerIdentifier == maskIdentifier &&
                   (*descriptionIt)->renderPassIndex == config.renderPassIndex) {
                ++descriptionIt;
            }

            auto maskObjects = getRasterMaskRenderObjects(rasterMaskRenderDescriptions, maskIdentifier);
            // Terrain displacement and depth testing can change coverage for the same cached geometry.
            const bool reuseVectorClip = lastRasterRead && !hasElevation && !maskObjects.empty() &&
                lastRasterRead->getRenderPassConfig().renderPassIndex == config.renderPassIndex &&
                std::equal(lastVectorMaskObjects.begin(), lastVectorMaskObjects.end(), maskObjects.begin(), maskObjects.end(),
                           [](const auto &previous, const auto &current) {
                               const auto *previousMask = dynamic_cast<const RasterMaskRenderObject *>(previous.get());
                               const auto *currentMask = dynamic_cast<const RasterMaskRenderObject *>(current.get());
                               return previousMask && currentMask && previousMask->geometry == currentMask->geometry;
                           });
            if (reuseVectorClip) {
                // Keep the vector bit alive until the next group's final read.
                auto options = lastRasterRead->getStencilOptions();
                options.clearAfter.clearMask = StencilBits::tileBoundary;
                lastRasterRead->setStencilOptions(options);
            } else if (!maskObjects.empty()) {
                RenderPassStencilOptions write;
                write.clearBefore.clearMask = StencilBits::vectorClip | StencilBits::tileBoundary;
                write.write.writeMask = StencilBits::vectorClip;
                write.write.reference = StencilBits::vectorClip;
                addRenderPass(newPasses, config, maskObjects, nullptr, write);
            }

            auto readEnd = descriptionIt;
            while (readEnd != groupBegin && (*(readEnd - 1))->renderObjects.empty()) {
                --readEnd;
            }
            lastRasterRead = nullptr;
            for (auto it = groupBegin; it != readEnd;) {
                const auto &tile = *it++;
                if (tile->renderObjects.empty() || (maskObjects.empty() && !tile->maskInverseRead)) {
                    continue;
                }
                auto objects = tile->renderObjects;
                while (!tile->maskingObject && it != readEnd && !(*it)->maskingObject &&
                       (*it)->maskInverseRead == tile->maskInverseRead) {
                    const auto &next = (*it++)->renderObjects;
                    objects.insert(objects.end(), next.begin(), next.end());
                }

                RenderPassStencilOptions read;
                read.rasterClip = true;
                if (!maskObjects.empty()) {
                    read.read.readMask = StencilBits::vectorClip;
                    read.read.reference = tile->maskInverseRead ? StencilBits::none : StencilBits::vectorClip;
                }
                if (tile->maskingObject) {
                    read.clearBefore.clearMask = StencilBits::tileBoundary;
                }
                if (maskObjects.empty()) {
                    read.clearAfter.clearMask = read.clearBefore.clearMask;
                } else if (it == readEnd) {
                    read.clearAfter.clearMask = StencilBits::tileBoundary | StencilBits::vectorClip;
                }
                auto *readPass = addRenderPass(newPasses, config, objects, tile->maskingObject, read);
                if (!maskObjects.empty()) {
                    lastRasterRead = readPass;
                }
            }
            lastVectorMaskObjects = std::move(maskObjects);
            continue;
        }
        lastRasterRead = nullptr;
        if (description->coverage) {
            flushRenderObjects(newPasses, renderObjects, lastMask, lastRenderPassIndex, lastStencilOptions, renderTarget);

            auto options = description->stencilOptions;
            // Explicit stencil reads already supply their own clip.
            const bool usesTileMask = !options.isEnabled();
            const auto tileMask = usesTileMask ? description->maskingObject : nullptr;
            options.coverage = description->coverage;
            std::vector<std::shared_ptr<RenderObjectInterface>> coverageObjects;
            do {
                const auto &objects = (*descriptionIt)->renderObjects;
                coverageObjects.insert(coverageObjects.end(), objects.begin(), objects.end());
                ++descriptionIt;
            } while (descriptionIt != orderedRenderDescriptions.end() &&
                     (*descriptionIt)->coverage == options.coverage &&
                     (!usesTileMask || (*descriptionIt)->maskingObject == tileMask));

            addRenderPass(newPasses, RenderPassConfig(description->renderPassIndex, false, renderTarget,
                                                     StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
                          coverageObjects, tileMask, options);
            continue;
        }
        if ((description->isSymbol != lastWasSymbol ||
             description->renderPassIndex != lastRenderPassIndex ||
             description->maskingObject != lastMask ||
             description->stencilOptions != lastStencilOptions) &&
            !renderObjects.empty()) {
            flushRenderObjects(newPasses, renderObjects, lastMask, lastRenderPassIndex, lastStencilOptions, renderTarget);
        }

        if (description->isModifyingMask || description->selfMasked) {
            flushRenderObjects(newPasses, renderObjects, lastMask, lastRenderPassIndex, lastStencilOptions, renderTarget);
            addRenderPass(newPasses, RenderPassConfig(description->renderPassIndex, description->selfMasked, renderTarget, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
                          description->renderObjects, description->maskingObject, description->stencilOptions);
        } else {
            renderObjects.insert(renderObjects.end(), description->renderObjects.begin(), description->renderObjects.end());
            lastMask = description->maskingObject;
            lastRenderPassIndex = description->renderPassIndex;
            lastStencilOptions = description->stencilOptions;
            lastWasSymbol = description->isSymbol;
        }
        ++descriptionIt;
    }
    flushRenderObjects(newPasses, renderObjects, lastMask, lastRenderPassIndex, lastStencilOptions, renderTarget);

    if (hasElevation) {
        for (const auto &pass : newPasses) {
            auto concretePass = std::dynamic_pointer_cast<RenderPass>(pass);
            if (!concretePass) {
                continue;
            }
            for (const auto &renderObject : pass->getRenderObjects()) {
                if (symbolRenderObjects.count(renderObject.get()) > 0) {
                    concretePass->setRequiresDepthTexture(true);
                    break;
                }
            }
        }
    }

    if (scissorRect) {
        for(const auto &pass: newPasses) {
            std::static_pointer_cast<RenderPass>(pass)->setScissoringRect(scissorRect);
        }
    }

    currentRenderPasses = newPasses;
    renderPassesDirty = false;
}

void Tiled2dMapVectorLayer::onAdded(const std::shared_ptr<::MapInterface> &mapInterface, int32_t layerIndex) {
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        ++styleLoadGeneration;
        styleRetryDelay = 1000;
        this->mapInterface = mapInterface;
        this->layerIndex = layerIndex;
        terrainConsumerActive = true;
    }
    const auto terrain = terrainForMap(mapInterface);
    std::atomic_store(&mapTerrain, terrain);
    if (terrain) {
        std::weak_ptr<Tiled2dMapVectorLayer> weakSelf = std::static_pointer_cast<Tiled2dMapVectorLayer>(shared_from_this());
        terrain->addConsumer(this, [weakSelf] {
            if (auto self = weakSelf.lock()) self->onMapTerrainChanged();
        }, [weakSelf](const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
            if (auto self = weakSelf.lock()) self->onMapTerrainTilesUpdated(tiles);
        });
    }
    updateDepthRenderingRequirement();

    if (!setupReady) {
        scheduleStyleJsonLoading();
        return;
    } else {
        setMapDescription(mapDescription);
        if (terrain && elevationProvider) {
            terrain->setSource(this, MapTerrain::SourceKind::vectorStyle, layerIndex,
                                  elevationProvider, elevationCoordinateSystemIdentifier,
                                  terrainLayerOrderForMap(mapInterface, layerIndex));
        }
    }
}

void Tiled2dMapVectorLayer::onRemoved() {
    terrainConsumerActive = false;
    if (const auto terrain = std::atomic_load(&mapTerrain)) {
        terrain->removeConsumer(this);
        terrain->removeSource(this);
        std::atomic_store(&mapTerrain, std::shared_ptr<MapTerrain>{});
    }
    std::atomic_store(&heightField, std::shared_ptr<TerrainHeightField>{});
    std::atomic_store(&sharedElevationProvider, std::shared_ptr<Tiled2dMapElevationProvider>{});
    terrainBackgroundActive = false;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        ++styleLoadGeneration;
        layerIndex = -1;
        setStyleLoadingError(std::nullopt);
    }
    notifyStyleLoadingErrors();
    auto const mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->getTouchHandler()->removeListener(std::dynamic_pointer_cast<TouchInterface>(shared_from_this()));

        if (auto camera3d = std::dynamic_pointer_cast<MapCamera3d>(mapInterface->getCamera())) {
            camera3d->setDepthRenderingRequired(this, false);
        }
    }

    for (const auto &[source, sourceDataManager]: sourceDataManagers) {
        sourceDataManager.syncAccess([](const auto &manager){
            manager->clear();
        });
    }
    for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
        sourceDataManager.syncAccess([](const auto &manager){
            manager->clear();
        });
    }

    Tiled2dMapLayer::onRemoved();

    if (backgroundLayer) {
        backgroundLayer->onRemoved();
    }

    this->layerIndex = -1;
}

void Tiled2dMapVectorLayer::pause() {
    isResumed = false;

    for (const auto &[source, sourceDataManager]: sourceDataManagers) {
        sourceDataManager.syncAccess([](const auto &manager){
            manager->pause();
        });
    }
    for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
        sourceDataManager.syncAccess([](const auto &manager){
            manager->pause();
        });
    }

    if (backgroundLayer) {
        backgroundLayer->pause();
    }
}

void Tiled2dMapVectorLayer::resume() {
    resume(false);
}

void Tiled2dMapVectorLayer::resume(bool setupManagers) {
    if (backgroundLayer) {
        backgroundLayer->resume();
    }

    for (const auto &[source, sourceDataManager]: sourceDataManagers) {
        sourceDataManager.syncAccess([setupManagers](const auto &manager){
            if (setupManagers) {
                manager->setup();
            } else {
                manager->resume();
            }
        });
    }
    for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
        sourceDataManager.syncAccess([setupManagers](const auto &manager){
            if (setupManagers) {
                manager->setup();
            } else {
                manager->resume();
            }
        });
    }

    isResumed = true;

    if (!noPendingStateUpdate.test_and_set()) {
        applyGlobalOrFeatureStateIfPossible(StateType::BOTH);
    }

    for (const auto &source: sourceInterfaces) {
        source.message(MFN(&Tiled2dMapSourceInterface::notifyTilesUpdates));
    }
}

void Tiled2dMapVectorLayer::setAlpha(float alpha) {
    if (this->alpha == alpha) {
        return;
    }
    this->alpha = alpha;
    for (const auto &[source, sourceDataManager]: sourceDataManagers) {
        sourceDataManager.message(MFN(&Tiled2dMapVectorSourceTileDataManager::setAlpha), alpha);
    }
    for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
        sourceDataManager.message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::setAlpha), alpha);
    }

    if (mapInterface)
        mapInterface->invalidate();
}

float Tiled2dMapVectorLayer::getAlpha() { return alpha; }


void Tiled2dMapVectorLayer::forceReload() {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!setupReady) {
        styleRetryDelay = 1000;
        scheduleStyleJsonLoading();
        return;
    }
    Tiled2dMapLayer::forceReload();
}

void Tiled2dMapVectorLayer::onLoadingTilesUpdated(const std::string &layerName, std::vector<::RectCoord> loadingTileBounds) {
    if (!elevationSourceId || layerName != *elevationSourceId) return;
    if (const auto terrain = std::atomic_load(&mapTerrain)) terrain->onLoadingTilesUpdated(this, loadingTileBounds);
}

void Tiled2dMapVectorLayer::onTilesUpdated(const std::string &layerName, VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos) {

    std::unique_lock<std::mutex> lock(setupMutex);
    setupCV.wait(lock, [this]{ return setupReady.load(); });

    if (elevationSourceId && layerName == *elevationSourceId) {
        if (mapInterface) mapInterface->invalidate();
        if (elevationProvider) {
            elevationProvider->onTilesUpdated(currentTileInfos);
            if (const auto terrain = std::atomic_load(&mapTerrain)) terrain->onTilesUpdated(this, currentTileInfos);
            // dem tiles are consumed on the CPU and never set up as graphics objects;
            // mark them ready here so the source can report readiness (offscreen rendering)
            std::vector<Tiled2dMapVersionedTileInfo> tilesReady;
            tilesReady.reserve(currentTileInfos.size());
            for (const auto &tileInfo : currentTileInfos) {
                tilesReady.push_back(tileInfo.tileInfo);
            }
            elevationSource.message(MFN(&Tiled2dMapRasterSource::setTilesReady), tilesReady);
            // the draped tiles follow the height field, which reports its own changes through
            // onHeightFieldReferenceChanged; only the CPU consumers re-resolve on every DEM update
        }
        return;
    }

    invalidateTilesState();
    auto sourceManager = sourceDataManagers.find(layerName);
    if (sourceManager != sourceDataManagers.end()) {
        sourceManager->second.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapVectorSourceTileDataManager::onRasterTilesUpdated), layerName, std::move(currentTileInfos));
    }
}

void Tiled2dMapVectorLayer::onTilesUpdated(const std::string &sourceName, VectorSet<Tiled2dMapVectorTileInfo> currentTileInfos) {

    std::unique_lock<std::mutex> lock(setupMutex);
    setupCV.wait(lock, [this]{ return setupReady.load(); });
    invalidateTilesState();
    
    auto sourceManager = sourceDataManagers.find(sourceName);
    if (sourceManager != sourceDataManagers.end()) {
        auto currentTileInfosCopy = currentTileInfos.copy(); // can only be moved into one of the two messages, so make a copy first.
        sourceManager->second.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapVectorSourceTileDataManager::onVectorTilesUpdated), sourceName, std::move(currentTileInfosCopy));
    }
    auto symbolSourceManager = symbolSourceDataManagers.find(sourceName);
    if (symbolSourceManager != symbolSourceDataManagers.end()) {
        symbolSourceManager->second.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapVectorSourceTileDataManager::onVectorTilesUpdated), sourceName, std::move(currentTileInfos));
    }
}

void Tiled2dMapVectorLayer::loadSpriteData(SpriteSourceDescription spriteSource, int scale, bool fromLocal) {
    auto lockSelfPtr = shared_from_this();
    auto mapInterface = this->mapInterface;
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    auto scheduler = mapInterface ? mapInterface->getScheduler() : nullptr;
    if (!camera || !scheduler) {
        return;
    }

    std::string scalePrefix = (scale == 3 ? "@3x" : (scale == 2 ? "@2x" : ""));
    std::stringstream ssTexture;
    std::stringstream ssData;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        ssTexture << spriteSource.baseUrl << scalePrefix << ".png";
        ssData << spriteSource.baseUrl << scalePrefix << ".json";
    }
    std::string urlTexture = ssTexture.str();
    std::string urlData = ssData.str();

    struct Context {
        std::atomic<size_t> counter;

        std::shared_ptr<DataLoaderResult> jsonResult;
        std::shared_ptr<TextureLoaderResult> textureResult;

        djinni::Promise<void> promise;
        Context(size_t c) : counter(c) {}
    };

    auto context = std::make_shared<Context>(2);

    std::shared_ptr<::djinni::Future<::DataLoaderResult>> jsonLoaderFuture;
    if(localDataProvider && fromLocal) {
        jsonLoaderFuture = std::make_shared<::djinni::Future<::DataLoaderResult>>(localDataProvider->loadSpriteJsonAsync(spriteSource.identifier, urlData, scale));
    } else {
        jsonLoaderFuture = std::make_shared<::djinni::Future<::DataLoaderResult>>(LoaderHelper::loadDataAsync(urlData, std::nullopt, loaders));
    }

    auto castedMe = std::static_pointer_cast<Tiled2dMapVectorLayer>(shared_from_this());
    std::weak_ptr<Tiled2dMapVectorLayer> weakSelf = castedMe;
    jsonLoaderFuture->then([context] (auto result) {
        context->jsonResult =  std::make_shared<DataLoaderResult>(result.get());
        
        if (--(context->counter) == 0) {
            context->promise.setValue();
        }
    });

    std::shared_ptr<::djinni::Future<::TextureLoaderResult>> textureLoaderFuture;
    if(localDataProvider && fromLocal) {
        textureLoaderFuture = std::make_shared<::djinni::Future<::TextureLoaderResult>>(localDataProvider->loadSpriteAsync(spriteSource.identifier, urlTexture, scale));
    } else {
        textureLoaderFuture = std::make_shared<::djinni::Future<::TextureLoaderResult>>(LoaderHelper::loadTextureAsync(urlTexture, std::nullopt, loaders, /*generateMipmaps=*/true));
    }

    textureLoaderFuture->then([context] (auto result) {
        context->textureResult = std::make_shared<TextureLoaderResult>(result.get());

        if (--(context->counter) == 0) {
            context->promise.setValue();
        }
    });

    auto selfActor = WeakActor<Tiled2dMapVectorLayer>(mailbox, castedMe);
    context->promise.getFuture().then([context, selfActor, fromLocal, weakSelf, spriteSource, scale] (auto result) {
        auto jsonResultStatus = context->jsonResult->status;
        auto textureResultStatus = context->textureResult->status;
        
#ifdef DEBUG
        auto self = weakSelf.lock();
        if (self) {
            if (scale == 3 && self->mapDescription->use3xSprites.has_value() == false && (jsonResultStatus != LoaderStatus::OK || textureResultStatus != LoaderStatus::OK)) {
                // We tried to load @3x sprite even though the user has not specified any use3xSprite flag
                // We do this to notify him ion case he or she forgot to set the flag
                // Since we could not find the @3x sprite we now load the @2x sprites
                self->loadSpriteData(spriteSource, 2, fromLocal);
                return;
            }
        }
#endif
        
        std::shared_ptr<SpriteData> jsonData;
        std::shared_ptr<::TextureHolderInterface> spriteTexture;
        
        if (jsonResultStatus == LoaderStatus::OK && context->jsonResult->data) {
#ifdef DEBUG
            auto self = weakSelf.lock();
            if (self) {
                if (scale == 3 && self->mapDescription->use3xSprites.has_value() == false) {
                    LogError <<= "You have not specified whether to use @3x sprites or not, yet we could fetch and find @3x sprites. Please either add 'use3xSprites': true to your style json or explicitly set it to false.";
                    abort();
                }
            }
#endif
            auto string = std::string((char*)context->jsonResult->data->buf(), context->jsonResult->data->len());
            nlohmann::json json;
            try
            {
                json = nlohmann::json::parse(string, nullptr, true, true);

                std::unordered_map<std::string, SpriteDesc> sprites;

                for (auto& [key, val] : json.items())
                {
                    sprites.insert({key, val.get<SpriteDesc>()});
                }

                jsonData = std::make_shared<SpriteData>(spriteSource.identifier, sprites);
            }
            catch (nlohmann::json::exception& ex)
            {
                LogError <<= ex.what();
            }
        }
        
        if (textureResultStatus == LoaderStatus::OK) {
            spriteTexture = context->textureResult->data;
        }
       
        if ((!jsonData || !spriteTexture) && fromLocal) {
            auto self = weakSelf.lock();
            if (self) {
                self->loadSpriteData(spriteSource, scale, false);
                return;
            }
        }
        if (jsonData && spriteTexture) {        
            selfActor.message(MFN(&Tiled2dMapVectorLayer::didLoadSpriteData), spriteSource.identifier, jsonData, spriteTexture);
        } else {
            selfActor.message(MFN(&Tiled2dMapVectorLayer::didFailSpriteData), spriteSource.identifier);
        }
    });
}

void Tiled2dMapVectorLayer::didLoadSpriteData(std::string spriteId, std::shared_ptr<SpriteData> spriteData, std::shared_ptr<::TextureHolderInterface> spriteTexture) {
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        this->sprites.insert_or_assign(spriteId, std::make_pair(spriteData, spriteTexture));
        failedSpriteIds.erase(spriteId);
    }

    for (const auto &[source, manager] : symbolSourceDataManagers) {
        manager.message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::setSprites), spriteId, spriteData, spriteTexture);
    }
    for (const auto &[source, manager] : sourceDataManagers) {
        manager.message(MFN(&Tiled2dMapVectorSourceTileDataManager::setSprites), spriteId, spriteData, spriteTexture);
    }

    // TODO: support multi sprite everywhere 
    // - Tiled2dMapVectorPolygonPatternTile
    // - Tiled2dMapVectorBackgroundSubLayer
    if (spriteId == "default" && backgroundLayer) {
        backgroundLayer->setSprites(spriteData, spriteTexture);
    }

    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorLayer::didFailSpriteData(std::string spriteId) {
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        failedSpriteIds.insert(std::move(spriteId));
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorLayer::setScissorRect(const std::optional<::RectI> &scissorRect) {
    {
        std::lock_guard<std::recursive_mutex> lock(renderPassMutex);
        this->scissorRect = scissorRect;
        renderPassesDirty = true;
    }
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorLayer::setSelectionDelegate(const std::weak_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> &selectionDelegate) {
    this->selectionDelegate = selectionDelegate;
    for (const auto &[source, sourceDataManager]: sourceDataManagers) {
        sourceDataManager.message(MFN(&Tiled2dMapVectorSourceTileDataManager::setSelectionDelegate), selectionDelegate);
    }
    for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
        sourceDataManager.message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::setSelectionDelegate), selectionDelegate);
    }
}

void Tiled2dMapVectorLayer::setSelectionDelegate(const std::shared_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> &selectionDelegate) {
    this->strongSelectionDelegate = selectionDelegate;
    this->selectionDelegate = selectionDelegate;
    setSelectionDelegate(std::weak_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface>(selectionDelegate));
}

namespace {
bool supportsLineMetricsUpdate(const std::shared_ptr<VectorLayerDescription> &description,
                               const std::shared_ptr<VectorMapDescription> &map) {
    const auto line = std::dynamic_pointer_cast<LineVectorLayerDescription>(description);
    if (!line || !line->style.requiresLineMetrics()) return true;
    const auto source = map->geoJsonSources.find(line->source);
    if (line->style.supportsSource(source == map->geoJsonSources.end() ? nullptr : source->second)) return true;
    LogError <<= "Line style update rejected: reload the GeoJSON source with lineMetrics enabled first";
    return false;
}
}

void Tiled2dMapVectorLayer::updateLayerDescriptions(const std::vector<std::shared_ptr<VectorLayerDescription>> &layerDescriptions) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!mapDescription || !mapInterface) return;

    struct UpdateVector {
        std::vector<Tiled2dMapVectorLayerUpdateInformation> symbolUpdates;
        std::vector<Tiled2dMapVectorLayerUpdateInformation> updates;
    };

    std::map<std::string, UpdateVector> updateInformationsMap;

    for (const auto layerDescription: layerDescriptions) {
        if (!layerDescription || !supportsLineMetricsUpdate(layerDescription, mapDescription)) continue;
        std::shared_ptr<VectorLayerDescription> legacyDescription;
        int32_t legacyIndex = -1;
        {
            std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
            size_t numLayers = mapDescription->layers.size();
            for (int index = 0; index < numLayers; index++) {
                if (mapDescription->layers[index]->identifier == layerDescription->identifier) {
                    legacyDescription = mapDescription->layers[index];
                    legacyIndex = index;
                    mapDescription->layers[index] = layerDescription;
                    break;
                }
            }
        }


        if (legacyIndex < 0) {
            return;
        }

        // Evaluate if a complete replacement of the tiles is needed (source/zoom adjustments may lead to a different set of created tiles)
        bool needsTileReplace = legacyDescription->getType() != layerDescription->getType()
                            || legacyDescription->source != layerDescription->source
        || legacyDescription->sourceLayer != layerDescription->sourceLayer
        || legacyDescription->minZoom != layerDescription->minZoom
        || legacyDescription->maxZoom != layerDescription->maxZoom
        || !((legacyDescription->filter == nullptr && layerDescription->filter == nullptr ) || (legacyDescription->filter && legacyDescription->filter->isEqual(layerDescription->filter)));

        auto existing = updateInformationsMap.find(layerDescription->source);
        if (existing != updateInformationsMap.end()) {
            if (layerDescription->getType() == VectorLayerType::symbol) {
                existing->second.symbolUpdates.push_back({layerDescription, legacyDescription, legacyIndex, needsTileReplace});
            } else {
                existing->second.updates.push_back({layerDescription, legacyDescription, legacyIndex, needsTileReplace});
            }
        } else {
            if (layerDescription->getType() == VectorLayerType::symbol) {
                updateInformationsMap.insert({ layerDescription->source, {{{layerDescription, legacyDescription, legacyIndex, needsTileReplace}}, {}}});
            } else {
                updateInformationsMap.insert({ layerDescription->source, {{}, {{layerDescription, legacyDescription, legacyIndex, needsTileReplace}}}});
            }
        }
    }

    for (const auto [updateSource, updateInformations]: updateInformationsMap) {
        if (!updateInformations.symbolUpdates.empty()) {
            for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
                if (updateSource == source) {
                    sourceDataManager.syncAccess([&objects = updateInformations.symbolUpdates] (const auto &manager) {
                        manager->updateLayerDescriptions(objects);
                    });
                }
            }
        } else if (!updateInformations.updates.empty()) {
            for (const auto &[source, sourceDataManager]: sourceDataManagers) {
                if (updateSource == source) {
                    sourceDataManager.syncAccess([&objects = updateInformations.updates] (const auto &manager) {
                        manager->updateLayerDescriptions(objects);
                    });
                }
            }
        }
    }

    updateDepthRenderingRequirement();
    tilesStillValid.store(false);
    mapInterface->invalidate();
}

void Tiled2dMapVectorLayer::updateLayerDescription(std::shared_ptr<VectorLayerDescription> layerDescription) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!mapDescription || !mapInterface || !layerDescription) return;
    if (!supportsLineMetricsUpdate(layerDescription, mapDescription)) return;
    std::shared_ptr<VectorLayerDescription> legacyDescription;
    int32_t legacyIndex = -1;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        size_t numLayers = mapDescription->layers.size();
        for (int index = 0; index < numLayers; index++) {
            if (mapDescription->layers[index]->identifier == layerDescription->identifier) {
                legacyDescription = mapDescription->layers[index];
                legacyIndex = index;
                mapDescription->layers[index] = layerDescription;
                break;
            }
        }
    }


    if (legacyIndex < 0) {
        return;
    }

    auto legacySource = legacyDescription->source;
    auto newSource = layerDescription->source;

    // Evaluate if a complete replacement of the tiles is needed (source/zoom adjustments may lead to a different set of created tiles)
    bool needsTileReplace = legacyDescription->getType() != layerDescription->getType()
                            || legacyDescription->source != layerDescription->source
                            || legacyDescription->sourceLayer != layerDescription->sourceLayer
                            || legacyDescription->minZoom != layerDescription->minZoom
                            || legacyDescription->maxZoom != layerDescription->maxZoom
                            || !((legacyDescription->filter == nullptr && layerDescription->filter == nullptr ) || (legacyDescription->filter && legacyDescription->filter->isEqual(layerDescription->filter)));

    if (layerDescription->getType() == VectorLayerType::symbol) {
        for (const auto &[source, sourceDataManager]: symbolSourceDataManagers) {
            if (legacySource == source || newSource == source) {
                sourceDataManager.message(MFN(&Tiled2dMapVectorSourceDataManager::updateLayerDescription), layerDescription, legacyIndex,
                                          needsTileReplace);
            }
        }
    } else {
        for (const auto &[source, sourceDataManager]: sourceDataManagers) {
            if (legacySource == source || newSource == source) {
                sourceDataManager.message(MFN(&Tiled2dMapVectorSourceDataManager::updateLayerDescription), layerDescription, legacyIndex,
                                          needsTileReplace);
            }
        }
    }

    updateDepthRenderingRequirement();
    tilesStillValid.store(false);
    mapInterface->invalidate();
}

std::optional<std::shared_ptr<FeatureContext>> Tiled2dMapVectorLayer::getFeatureContext(int64_t identifier) {
    for (const auto &[source, vectorTileSource] : vectorTileSources) {
        VectorSet<Tiled2dMapVectorTileInfo> currentTileInfos;
        try {
            currentTileInfos = vectorTileSource.converse(MFN(&Tiled2dMapVectorSource::getCurrentTiles)).get();
        } catch (const std::exception &e) {
            LogError << "Exception while getting future result: " <<= e.what();
            continue;
        }

        for (auto const &tile: currentTileInfos) {
            for (auto it = tile.layerFeatureMaps->begin(); it != tile.layerFeatureMaps->end(); it++) {
                for (auto const &[featureContext, geometry]: *it->second) {
                    if (featureContext->identifier == identifier) {
                        return featureContext;
                    }
                }
            }
        }
    }
    
    return std::nullopt;
}

std::shared_ptr<VectorLayerDescription> Tiled2dMapVectorLayer::getLayerDescriptionWithIdentifier(std::string identifier) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (mapDescription) {
        auto it = std::find_if(mapDescription->layers.begin(), mapDescription->layers.end(),
            [&identifier](const auto& layer) {
                return layer->identifier == identifier;
            });

        if (it != mapDescription->layers.end()) {
            return (*it)->clone();
        }
    }
    return nullptr;
}

// Touch Interface
bool Tiled2dMapVectorLayer::onTouchDown(const Vec2F &posScreen) {
    return interactionManager && interactionManager->onTouchDown(posScreen);
}

bool Tiled2dMapVectorLayer::onClickUnconfirmed(const Vec2F &posScreen) {
    return interactionManager && interactionManager->onClickUnconfirmed(posScreen);
}

bool Tiled2dMapVectorLayer::onClickConfirmed(const Vec2F &posScreen) {
    if (!interactionManager) return false;
    if (interactionManager->onClickConfirmed(posScreen)) {
        return true;
    }
    auto mapInterface = this->mapInterface;
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return false;
    }
    if(strongSelectionDelegate) {
        return strongSelectionDelegate->didClickBackgroundConfirmed(camera->coordFromScreenPosition(posScreen));
    } else if (auto ptr = selectionDelegate.lock()) {
        return ptr->didClickBackgroundConfirmed(camera->coordFromScreenPosition(posScreen));
    }
    return false;
}

void Tiled2dMapVectorLayer::performClick(const Coord &coord) {
    const auto mapInterface = this->mapInterface;
    const auto camera = mapInterface ? mapInterface->getCamera() : nullptr;

    if (!camera) {
        return;
    }
    
    const auto screenPos = camera->screenPosFromCoord(coord);
    onClickConfirmed(screenPos);
}

bool Tiled2dMapVectorLayer::onDoubleClick(const Vec2F &posScreen) {
    return interactionManager && interactionManager->onDoubleClick(posScreen);
}

bool Tiled2dMapVectorLayer::onLongPress(const Vec2F &posScreen) {
    return interactionManager && interactionManager->onLongPress(posScreen);
}

bool Tiled2dMapVectorLayer::onHover(const Vec2F &posScreen) {
    return interactionManager && interactionManager->onHover(posScreen);
}

bool Tiled2dMapVectorLayer::onHoverComplete() {
    return interactionManager && interactionManager->onHoverComplete();
}

bool Tiled2dMapVectorLayer::onMove(const Vec2F &deltaScreen, bool confirmed, bool doubleClick) {
    return interactionManager && interactionManager->onMove(deltaScreen, confirmed, doubleClick);
}

bool Tiled2dMapVectorLayer::onMoveComplete() {
    return interactionManager && interactionManager->onMoveComplete();
}

bool Tiled2dMapVectorLayer::onOneFingerDoubleClickMoveComplete() {
    return interactionManager && interactionManager->onOneFingerDoubleClickMoveComplete();
}

bool Tiled2dMapVectorLayer::onTwoFingerClick(const Vec2F &posScreen1, const Vec2F &posScreen2) {
    return interactionManager && interactionManager->onTwoFingerClick(posScreen1, posScreen2);
}

bool Tiled2dMapVectorLayer::onTwoFingerMove(const std::vector<::Vec2F> &posScreenOld, const std::vector<::Vec2F> &posScreenNew) {
    return interactionManager && interactionManager->onTwoFingerMove(posScreenOld, posScreenNew);
}

bool Tiled2dMapVectorLayer::onScroll(const Vec2F &posScreen, float scrollDelta) {
    return interactionManager && interactionManager->onScroll(posScreen, scrollDelta);
}

bool Tiled2dMapVectorLayer::onTwoFingerMoveComplete() {
    return interactionManager && interactionManager->onTwoFingerMoveComplete();
}

void Tiled2dMapVectorLayer::clearTouch() {
    if (interactionManager) interactionManager->clearTouch();
}

std::optional<std::string> Tiled2dMapVectorLayer::getStyleMetadataJson() {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    return metadata;
}

void Tiled2dMapVectorLayer::applyPendingFeatureStates() {
    decltype(pendingFeatureStates) updates;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        updates.swap(pendingFeatureStates);
    }
    if (updates.empty()) return;
    for (const auto &[identifier, properties] : updates) {
        uint64_t id;
        const auto parsed = std::from_chars(identifier.data(), identifier.data() + identifier.size(), id);
        if (parsed.ec != std::errc{} || parsed.ptr != identifier.data() + identifier.size()) continue;
        const auto previous = featureStateManager->snapshot(id);
        featureStateManager->setFeatureState(identifier, properties);
        const auto requested = featureStateManager->snapshot(id);
        for (const auto &[source, manager] : symbolSourceDataManagers) manager.syncAccess([&](const auto &manager) {
            manager->onFeatureStateChanged(id, previous, requested);
        });
    }
    applyGlobalOrFeatureStateIfPossible(StateType::FEATURE);
}

void Tiled2dMapVectorLayer::setFeatureState(const std::string & identifier, const std::unordered_map<std::string, VectorLayerFeatureInfoValue> & properties) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    pendingFeatureStates[identifier] = properties;
    tilesStillValid = false;
    if (mapInterface) mapInterface->invalidate();
}

void Tiled2dMapVectorLayer::setGlobalState(const std::unordered_map<std::string, VectorLayerFeatureInfoValue> &properties) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    auto changed = featureStateManager->setGlobalState(properties);
    if (changed.empty()) return;
    pendingGlobalKeys.merge(changed);
    applyGlobalOrFeatureStateIfPossible(StateType::GLOBAL);
}

void Tiled2dMapVectorLayer::applyGlobalOrFeatureStateIfPossible(StateType type) {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    auto mapInterface = this->mapInterface;
    auto mapDescription = this->mapDescription;
    if(!mapInterface || !mapDescription || !isResumed) {
        noPendingStateUpdate.clear();
        return;
    }

    const auto globalChanged = [&](const UsedKeysCollection &usedKeys) {
        return type != StateType::FEATURE && std::any_of(usedKeys.globalStateKeys.begin(), usedKeys.globalStateKeys.end(),
            [&](InternedString key) { return pendingGlobalKeys.contains(key); });
    };
    const auto isRelevant = [&](const UsedKeysCollection &usedKeys) {
        return globalChanged(usedKeys) ||
               ((type == StateType::FEATURE || type == StateType::BOTH) && !usedKeys.featureStateKeys.empty());
    };

    std::unordered_map<std::string, std::vector<SymbolLayerReload>> sourceLayerIdentifiersMap;
    std::unordered_map<std::string, std::vector<std::tuple<std::shared_ptr<VectorLayerDescription>, int32_t>>> sourcelayerDescriptionIndexMap;
    std::unordered_map<std::string, std::vector<std::string>> symbolLayerIdentifiersNeedingStyleRefresh;
    int32_t layerIndex = -1;
    for (const auto &layerDescription : mapDescription->layers) {
        layerIndex++;

        const bool filterChanged = layerDescription->filter && isRelevant(layerDescription->filter->getUsedKeys());
        if (layerDescription->getType() == VectorLayerType::symbol) {
            const auto symbol = std::static_pointer_cast<SymbolVectorLayerDescription>(layerDescription);
            if (type == StateType::FEATURE && (symbol->featureStateTransitions || symbol->keepAlive)) continue;
            const auto evaluatorChanged = [&](const auto &evaluator) {
                const auto value = evaluator.getValue();
                return value && globalChanged(value->getUsedKeys());
            };
            const bool contentChanged = type != StateType::FEATURE &&
                (evaluatorChanged(symbol->style.textFieldEvaluator) ||
                 evaluatorChanged(symbol->style.textFontEvaluator) ||
                 (symbol->keepAlive && evaluatorChanged(symbol->style.iconImageEvaluator)));
            if (filterChanged || contentChanged) {
                sourceLayerIdentifiersMap[symbol->source].push_back({symbol->sourceLayer, symbol->identifier, contentChanged});
            } else if (isRelevant(symbol->getUsedKeys())) {
                symbolLayerIdentifiersNeedingStyleRefresh[symbol->source].push_back(symbol->identifier);
            }
        } else if (filterChanged) {
            sourcelayerDescriptionIndexMap[layerDescription->source].push_back({layerDescription, layerIndex});
        }
    }

    for (const auto &[source, sourceLayerIdentifiers]: sourceLayerIdentifiersMap) {
        const auto &symbolManager = symbolSourceDataManagers.find(source);
        if (symbolManager != symbolSourceDataManagers.end()) {
            symbolManager->second.message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::reloadLayerContent), sourceLayerIdentifiers);
        }
    }
    for (const auto &[source, descriptionIndexPairs]: sourcelayerDescriptionIndexMap) {
        const auto &dataManager = sourceDataManagers.find(source);
        if (dataManager != sourceDataManagers.end()) {
            dataManager->second.message(MFN(&Tiled2dMapVectorSourceTileDataManager::reloadLayerContent), descriptionIndexPairs);
        }
    }
    for (const auto &[source, layerIdentifiers]: symbolLayerIdentifiersNeedingStyleRefresh) {
        const auto &symbolManager = symbolSourceDataManagers.find(source);
        if (symbolManager != symbolSourceDataManagers.end()) {
            symbolManager->second.message(MFN(&Tiled2dMapVectorSourceSymbolDataManager::refreshLayerStyle), layerIdentifiers);
        }
    }

    if (type != StateType::FEATURE) pendingGlobalKeys.clear();
    tilesStillValid.store(false);
    mapInterface->invalidate();
}

LayerReadyState Tiled2dMapVectorLayer::getSpriteReadyState() {
    std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
    if (!mapDescription) {
        return LayerReadyState::NOT_READY;
    }
    // Raster lookup sheets are required: without them the tile hides its render objects.
    // Other sprite sheets remain optional after their loading attempt has completed.
    for (const auto &layer : mapDescription->layers) {
        const auto rasterLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(layer);
        if (!rasterLayer || !rasterLayer->textureLookup) {
            continue;
        }
        const auto &lookup = rasterLayer->textureLookup->sprite;
        const auto sheet = lookup.sheet.empty() ? "default" : lookup.sheet;
        if (failedSpriteIds.count(sheet) != 0) {
            return LayerReadyState::ERROR;
        }
        const auto loaded = sprites.find(sheet);
        if (loaded != sprites.end()) {
            if (!loaded->second.first || !loaded->second.second ||
                loaded->second.first->sprites.count(lookup.icon) == 0) {
                return LayerReadyState::ERROR;
            }
        } else if (std::none_of(mapDescription->sprites.begin(), mapDescription->sprites.end(),
                                [&](const auto &source) { return source.identifier == sheet; })) {
            return LayerReadyState::ERROR;
        }
    }
    for (const auto &source : mapDescription->sprites) {
        if (sprites.count(source.identifier) == 0 && failedSpriteIds.count(source.identifier) == 0) {
            return LayerReadyState::NOT_READY;
        }
    }
    return LayerReadyState::READY;
}

LayerReadyState Tiled2dMapVectorLayer::isReadyToRenderOffscreen() {
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        if (styleLoadingError) return LayerReadyState::ERROR;
        if (!mapDescription || !setupReady) return LayerReadyState::NOT_READY;
        if (!pendingFeatureStates.empty()) return LayerReadyState::NOT_READY;
        const auto spriteState = getSpriteReadyState();
        if (spriteState != LayerReadyState::READY) return spriteState;
    }
    // Source managers are stable once setupReady is published. Never wait for
    // their mailboxes while holding the style mutex used by their callbacks.
    auto ready = Tiled2dMapLayer::isReadyToRenderOffscreen();
    if (ready != LayerReadyState::READY) {
        return ready;
    }
    // A source reports READY once it has queued its tile update on this layer's mailbox. Until
    // onTilesUpdated forwards that update, the managers still hold the old tile states and report
    // READY without any visible tile. The mailbox pops a message before running it, so take its
    // lock to wait for a running notification. Release it before querying the managers: they call
    // back into this layer while holding their own mailbox.
    if (const auto selfMailbox = mailbox) {
        std::lock_guard<std::recursive_mutex> lock(selfMailbox->receivingMutex);
        if (!selfMailbox->isEmpty()) {
            return LayerReadyState::NOT_READY;
        }
    }
    for (const auto &sourceDataManager : sourceDataManagers) {
        auto managerState = sourceDataManager.second.syncAccess([visible = !isHidden](const auto &manager) {
            const auto state = manager->isReadyToRenderOffscreen();
            return state == LayerReadyState::READY && visible && manager->hasPendingRenderPasses()
                ? LayerReadyState::NOT_READY : state;
        });
        if (managerState != LayerReadyState::READY) {
            return managerState;
        }
    }
    for (const auto &symbolDataManager : symbolSourceDataManagers) {
        auto managerState = symbolDataManager.second.syncAccess([](const auto &manager) {
            return manager->isReadyToRenderOffscreen();
        });
        if (managerState != LayerReadyState::READY) return managerState;
    }
    if (const auto field = std::atomic_load(&heightField); field && !field->isUpToDate()) {
        return LayerReadyState::NOT_READY;
    }
    if (backgroundLayer && !backgroundLayer->isTerrainBackgroundUpToDate()) {
        return LayerReadyState::NOT_READY;
    }
    if (!isHidden) {
        std::lock_guard<std::recursive_mutex> lock(renderPassMutex);
        if (renderPassesDirty) return LayerReadyState::NOT_READY;
    }
    // A camera change can precede the throttled symbol/collision update. Offscreen
    // capture must wait for that update instead of accepting the previous placement.
    if (!isHidden && !symbolSourceDataManagers.empty() && collisionManager) {
        const auto map = mapInterface;
        const auto camera = map ? map->getCamera() : nullptr;
        const auto context = map ? map->getRenderingContext() : nullptr;
        if (!camera || !context) return LayerReadyState::NOT_READY;
        const auto viewportSize = context->getViewportSize();
        if (camera->asCameraInterface()->getVpMatrix() != lastSymbolPlacementVpMatrix ||
            viewportSize.x != lastSymbolPlacementViewportSize.x ||
            viewportSize.y != lastSymbolPlacementViewportSize.y) {
            return LayerReadyState::NOT_READY;
        }
    }
    // Collision detection runs after symbol buffer updates. Its visibility changes
    // must reach the buffers in the next preparation pass before offscreen capture.
    if (!isHidden &&
        (isAnimating.load() || tilesRequireInvalidate.load() || !tilesStillValid.load() ||
         (!symbolSourceDataManagers.empty() && collisionManager && !prevCollisionStillValid.load()))) {
        return LayerReadyState::NOT_READY;
    }
    return ready;
}

void Tiled2dMapVectorLayer::enableAnimations(bool enabled) {
    this->animationsEnabled = enabled;
    for (const auto &[source, manager] : symbolSourceDataManagers) {
        manager.syncAccess([enabled](const std::shared_ptr<Tiled2dMapVectorSourceSymbolDataManager> manager) {
            manager->enableAnimations(enabled);
        });
    }
}

void Tiled2dMapVectorLayer::setMinZoomLevelIdentifier(std::optional<int32_t> value) {
    Tiled2dMapLayer::setMinZoomLevelIdentifier(value);
}

std::optional<int32_t> Tiled2dMapVectorLayer::getMinZoomLevelIdentifier() {
    return Tiled2dMapLayer::getMinZoomLevelIdentifier();
}

void Tiled2dMapVectorLayer::setMaxZoomLevelIdentifier(std::optional<int32_t> value) {
    Tiled2dMapLayer::setMaxZoomLevelIdentifier(value);
}

std::optional<int32_t> Tiled2dMapVectorLayer::getMaxZoomLevelIdentifier() {
    return Tiled2dMapLayer::getMaxZoomLevelIdentifier();
}

void Tiled2dMapVectorLayer::invalidateCollisionState() {
    prevCollisionStillValid.store(false);
    tilesStillValid.store(false);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorLayer::invalidateTilesState() {
    tilesStillValid.store(false);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapVectorLayer::setReadyStateListener(const /*not-null*/ std::shared_ptr<::Tiled2dMapReadyStateListener> & listener) {
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        readyStateListener = listener;
        lastReadyState.reset();
    }
    updateReadyStateListenerIfNeeded();
}

void Tiled2dMapVectorLayer::updateReadyStateListenerIfNeeded() {
    std::shared_ptr<Tiled2dMapReadyStateListener> listener;
    uint64_t generation;
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        listener = readyStateListener;
        generation = styleLoadGeneration;
    }
    if (!listener) return;
    const auto newState = isReadyToRenderOffscreen();
    {
        std::lock_guard<std::recursive_mutex> lock(mapDescriptionMutex);
        if (listener != readyStateListener || generation != styleLoadGeneration || newState == lastReadyState) return;
        lastReadyState = newState;
    }
    listener->stateUpdate(newState);
}



/// Returns a list of all the point feature contexts that are currently visible on the screen. This method is blocking and should be run on a background thread
/// - Parameters:
///   - paddingPc: padding in percentage, where  0 = consider entire screen and 1.0 = considered rect is half of full width and height
///   - sourceLayer: If given, only consider this layer (can greatly improve speed)
std::vector<VectorLayerFeatureCoordInfo> Tiled2dMapVectorLayer::getVisiblePointFeatureContexts(float paddingPc, const std::optional<std::string> & sourceLayer) {
    auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
    if (!camera) {
        return {};
    }

    std::vector<VectorLayerFeatureCoordInfo> features = {};

    for (const auto &[source, vectorTileSource] : vectorTileSources) {
        VectorSet<Tiled2dMapVectorTileInfo> currentTileInfos;
        try {
            currentTileInfos = vectorTileSource.converse(MFN(&Tiled2dMapVectorSource::getCurrentTiles)).get();
        } catch (const std::exception &e) {
            LogError << "Exception while getting future result: " <<= e.what();
            continue;
        }

        for (auto const &tile: currentTileInfos) {
            for (auto it = tile.layerFeatureMaps->begin(); it != tile.layerFeatureMaps->end(); it++) {
                if (sourceLayer.has_value() && it->first != *sourceLayer) {
                    continue;
                }
                for (auto const &[featureContext, geometry]: *it->second) {
                    for (auto const &points: geometry->getPointCoordinates()) {
                        for (auto const &point: points) {
                            const auto coord = Vec2DHelper::toCoord(point, tile.tileInfo.tileInfo.bounds.topLeft.systemIdentifier);
                            bool isVisible = camera->coordIsVisibleOnScreen(coord, paddingPc);

                            if (isVisible) {
                                features.push_back(VectorLayerFeatureCoordInfo(featureContext->getFeatureInfo(*stringTable), coord));
                            }
                        }
                    }
                }
            }
        }
    }

    return features;
}

void Tiled2dMapVectorLayer::setRasterRendering(const std::string &identifier, const std::shared_ptr<RasterRenderingInterface> &rendering) {
    std::lock_guard<std::mutex> lock(rasterRenderingMutex);
    if (mapInterface) throw std::logic_error("Set raster rendering before adding the vector layer to a map");
    if (rendering) rasterRenderings[identifier] = rendering;
    else rasterRenderings.erase(identifier);
}

std::shared_ptr<RasterRenderingInterface> Tiled2dMapVectorLayer::getRasterRendering(const std::string &identifier) {
    std::lock_guard<std::mutex> lock(rasterRenderingMutex);
    const auto it = rasterRenderings.find(identifier);
    return it == rasterRenderings.end() ? nullptr : it->second;
}
