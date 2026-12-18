/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapRasterSource.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "DataLoaderResult.h"
#include "LambdaTask.h"
#include "TextureLoaderResultFutureInterface.h"
#include "LoaderHelper.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

#if defined(__ANDROID__)
// Transfer Android textures (for non-native paths) to prevent additional platform pixel buffers after rgba conversion
static constexpr bool transferPlatformTextures = true;
#else
static constexpr bool transferPlatformTextures = false;
#endif

static bool crossfadeDrawPreviousLayersForConfig(const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig) {
    auto vectorLayerConfig = std::dynamic_pointer_cast<Tiled2dMapVectorLayerConfig>(layerConfig);
    return vectorLayerConfig && vectorLayerConfig->getCrossfadeDrawPreviousLayers();
}

static std::optional<double> currentCrossfadeZoomIdentifier(const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                                            double zoom) {
    auto vectorLayerConfig = std::dynamic_pointer_cast<Tiled2dMapVectorLayerConfig>(layerConfig);
    if (!vectorLayerConfig) {
        return std::nullopt;
    }

    const double zoomIdentifier = vectorLayerConfig->getZoomIdentifier(zoom);
    if (!std::isfinite(zoomIdentifier)) {
        return std::nullopt;
    }

    return zoomIdentifier;
}

static std::optional<double> roundedCurrentCrossfadeZoomIdentifier(const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                                                   double zoom) {
    const auto zoomIdentifier = currentCrossfadeZoomIdentifier(layerConfig, zoom);
    if (!zoomIdentifier) {
        return std::nullopt;
    }

    return std::round(*zoomIdentifier * 100.0) / 100.0;
}

Tiled2dMapRasterSource::Tiled2dMapRasterSource(const MapConfig &mapConfig,
                                               const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                               const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                                               const std::shared_ptr<SchedulerInterface> &scheduler,
                                               const std::vector<std::shared_ptr<::LoaderInterface>> & loaders,
                                               const WeakActor<Tiled2dMapRasterSourceListener> &listener,
                                               float screenDensityPpi,
                                               std::string layerName)
    : Tiled2dMapSource<std::shared_ptr<TextureLoaderResult>, std::shared_ptr<::TextureHolderInterface>>(
          mapConfig, layerConfig, conversionHelper, scheduler, screenDensityPpi, loaders.size(), layerName)
    , loaders(loaders)
    , rasterLayerActor(listener)
    , crossfadeDrawPreviousLayers(crossfadeDrawPreviousLayersForConfig(layerConfig))
{
    cachedTilePromotionEnabled = true;
}

void Tiled2dMapRasterSource::onVisibleBoundsChanged(const ::RectCoord &visibleBounds, int curT, double zoom) {
    const auto previousVisibleTilesHash = lastVisibleTilesHash;
    Tiled2dMapSource::onVisibleBoundsChanged(visibleBounds, curT, zoom);

    if (!crossfadeDrawPreviousLayers || !forceDrawPreviousLayers || isPaused.load()) {
        return;
    }

    const auto zoomIdentifier = roundedCurrentCrossfadeZoomIdentifier(layerConfig, curZoom);
    if (!zoomIdentifier) {
        return;
    }

    if (previousVisibleTilesHash != lastVisibleTilesHash) {
        lastCrossfadeZoomIdentifier = *zoomIdentifier;
        return;
    }

    if (lastCrossfadeZoomIdentifier && *lastCrossfadeZoomIdentifier == *zoomIdentifier) {
        return;
    }

    lastCrossfadeZoomIdentifier = *zoomIdentifier;
    updateZoomLevelFades();
    notifyTilesUpdates();
}

void Tiled2dMapRasterSource::onCameraChange(const std::vector<float> &viewMatrix,
                                            const std::vector<float> &projectionMatrix,
                                            const ::Vec3D &origin,
                                            float verticalFov,
                                            float horizontalFov,
                                            float width,
                                            float height,
                                            float focusPointAltitude,
                                            const ::Coord &focusPointPosition,
                                            float zoom,
                                            const std::optional<::Vec3D> &cameraPosition,
                                            ::MapCamera3dMode cameraMode) {
    const auto previousVisibleTilesHash = lastVisibleTilesHash;
    Tiled2dMapSource::onCameraChange(viewMatrix, projectionMatrix, origin, verticalFov, horizontalFov, width, height,
                                     focusPointAltitude, focusPointPosition, zoom, cameraPosition, cameraMode);

    if (!crossfadeDrawPreviousLayers || !forceDrawPreviousLayers || isPaused.load()) {
        return;
    }

    const auto zoomIdentifier = roundedCurrentCrossfadeZoomIdentifier(layerConfig, curZoom);
    if (!zoomIdentifier) {
        return;
    }

    if (previousVisibleTilesHash != lastVisibleTilesHash) {
        lastCrossfadeZoomIdentifier = *zoomIdentifier;
        return;
    }

    if (lastCrossfadeZoomIdentifier && *lastCrossfadeZoomIdentifier == *zoomIdentifier) {
        return;
    }

    lastCrossfadeZoomIdentifier = *zoomIdentifier;
    updateZoomLevelFades();
    notifyTilesUpdates();
}

bool Tiled2dMapRasterSource::isTileAvailableFromCache(Tiled2dMapTileInfo tile) const {
    auto const url = layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier);
    for (const auto &loader : loaders) {
        if (auto hasCached = loader->hasCached(url); hasCached.has_value()) {
            return *hasCached;
        }
    }
    return false;
}

void Tiled2dMapRasterSource::cancelLoad(Tiled2dMapTileInfo tile, size_t loaderIndex) {
    std::string const url = layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier);
    loaders[loaderIndex]->cancel(url);
}

::djinni::Future<std::shared_ptr<TextureLoaderResult>> Tiled2dMapRasterSource::loadDataAsync(Tiled2dMapTileInfo tile, size_t loaderIndex) {
    std::string const url = layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier);
    auto promise = std::make_shared<::djinni::Promise<std::shared_ptr<TextureLoaderResult>>>();
    loaders[loaderIndex]->loadTextureAsync(url, std::nullopt, /*generateMipmaps=*/true, /*premultiplyAlpha=*/true).then([promise](::djinni::Future<::TextureLoaderResult> result) {
        promise->setValue(std::make_shared<TextureLoaderResult>(result.get()));
    });
    return promise->getFuture();
}

djinni::Future<std::shared_ptr<TextureLoaderResult>> Tiled2dMapRasterSource::getDataRefreshFuture(std::shared_ptr<TextureLoaderResult> loadedData) {
    auto promise = std::make_shared<djinni::Promise<std::shared_ptr<TextureLoaderResult>>>();
    loadedData->refresh->get().then([promise](djinni::Future<TextureLoaderResult> result) {
        promise->setValue(std::make_shared<TextureLoaderResult>(result.get()));
    });
    return promise->getFuture();
}

::djinni::Future<TextureLoaderResult> Tiled2dMapRasterSource::loadElevationTexture(
    const std::string &url, size_t loaderIndex, const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory) {
    const auto &loader = loaders[loaderIndex];

    if (!graphicsFactory) return loader->loadTextureAsync(url, std::nullopt, /*generateMipmaps=*/false, /*premultiplyAlpha=*/false);
    const bool supportsNativeDecoding = graphicsFactory->supportsTextureDecoding();

    if (!supportsNativeDecoding && !transferPlatformTextures) {
        return loader->loadTextureAsync(url, std::nullopt, /*generateMipmaps=*/false, /*premultiplyAlpha=*/false);
    }

    auto promise = std::make_shared<djinni::Promise<TextureLoaderResult>>();
    auto future = promise->getFuture();
    const auto loadLegacy = [promise, weakLoader = std::weak_ptr<LoaderInterface>(loader), graphicsFactory, url] {
        if (auto loader = weakLoader.lock()) {
            loader->loadTextureAsync(url, std::nullopt, /*generateMipmaps=*/false, /*premultiplyAlpha=*/false).then([promise, graphicsFactory](auto texture) {
                try {
                    auto result = texture.get();
                    if (transferPlatformTextures) {
                        result = LoaderHelper::transferToNativeTexture(std::move(result), graphicsFactory);
                    }
                    promise->setValue(std::move(result));
                } catch (...) {
                    promise->setValue(TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER, "texture_load", nullptr));
                }
            });
        } else {
            promise->setValue(TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER, "Cancelled", nullptr));
        }
    };

    if (!supportsNativeDecoding) {
        loadLegacy();
        return future;
    }

    loader->loadDataAsync(url, std::nullopt).then(
        [promise, graphicsFactory, scheduler = scheduler, loadLegacy, url](auto response) {
            try {
                auto data = response.get();
                if (data.status == LoaderStatus::NOOP) {
                    loadLegacy();
                    return;
                }
                if (data.status != LoaderStatus::OK || !data.data) {
                    promise->setValue(TextureLoaderResult(nullptr, data.etag, data.status, data.errorCode, nullptr));
                    return;
                }
                const auto workScheduler = scheduler.lock();
                if (!workScheduler) {
                    promise->setValue(TextureLoaderResult(nullptr, data.etag, LoaderStatus::ERROR_OTHER, "Cancelled", nullptr));
                    return;
                }
                workScheduler->addTask(std::make_shared<LambdaTask>(
                    TaskConfig("DEM_decode_" + url, 0, TaskPriority::NORMAL, ExecutionEnvironment::COMPUTATION),
                    [promise, graphicsFactory, loadLegacy, data = std::move(data)] {
                        try {
                            auto texture = graphicsFactory->decodeTexture(*data.data, true);
                            if (!texture) {
                                loadLegacy();
                                return;
                            }
                            promise->setValue(TextureLoaderResult(texture, data.etag, LoaderStatus::OK, data.errorCode, nullptr));
                        } catch (...) {
                            promise->setValue(TextureLoaderResult(nullptr, data.etag, LoaderStatus::ERROR_OTHER, "texture_decode", nullptr));
                        }
                    }));
            } catch (...) {
                promise->setValue(TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER, "data_load", nullptr));
            }
        });
    return future;
}

bool Tiled2dMapRasterSource::hasExpensivePostLoadingTask() {
    return false;
}

std::shared_ptr<::TextureHolderInterface> Tiled2dMapRasterSource::postLoadingTask(std::shared_ptr<TextureLoaderResult> loadedData,
                                                                                  Tiled2dMapTileInfo tile, uint64_t requestId, std::stop_token stopToken) {
    return loadedData->data;
}

bool Tiled2dMapRasterSource::shouldRetainLoadedTileUntilReplacementReady() const {
    return Tiled2dMapSource::shouldRetainLoadedTileUntilReplacementReady() ||
           (crossfadeDrawPreviousLayers && forceDrawPreviousLayers);
}

#include "Tiled2dMapSourceImpl.h"

static std::optional<Tiled2dMapZoomLevelInfo> zoomLevelInfoForIdentifier(const std::vector<Tiled2dMapZoomLevelInfo> &zoomLevelInfos,
                                                                         int32_t zoomIdentifier) {
    for (const auto &zoomLevelInfo : zoomLevelInfos) {
        if (zoomLevelInfo.zoomLevelIdentifier == zoomIdentifier) {
            return zoomLevelInfo;
        }
    }
    return std::nullopt;
}

static std::pair<int, int> childTileScale(const std::vector<Tiled2dMapZoomLevelInfo> &zoomLevelInfos,
                                          int32_t childZoomIdentifier,
                                          int32_t parentZoomIdentifier) {
    if (childZoomIdentifier <= parentZoomIdentifier) {
        return {0, 0};
    }

    const auto childZoomLevelInfo = zoomLevelInfoForIdentifier(zoomLevelInfos, childZoomIdentifier);
    const auto parentZoomLevelInfo = zoomLevelInfoForIdentifier(zoomLevelInfos, parentZoomIdentifier);
    if (childZoomLevelInfo && parentZoomLevelInfo) {
        if (parentZoomLevelInfo->numTilesX <= 0 || parentZoomLevelInfo->numTilesY <= 0 ||
            childZoomLevelInfo->numTilesX % parentZoomLevelInfo->numTilesX != 0 ||
            childZoomLevelInfo->numTilesY % parentZoomLevelInfo->numTilesY != 0) {
            return {0, 0};
        }
        return {childZoomLevelInfo->numTilesX / parentZoomLevelInfo->numTilesX,
                childZoomLevelInfo->numTilesY / parentZoomLevelInfo->numTilesY};
    }

    const int zoomDelta = childZoomIdentifier - parentZoomIdentifier;
    if (zoomDelta <= 0 || zoomDelta > 16) {
        return {0, 0};
    }
    const int scale = 1 << zoomDelta;
    return {scale, scale};
}

static Tiled2dMapTileInfo tileLookupKey(const RectCoord &boundsHint, int x, int y, int t, int32_t zoomIdentifier) {
    return Tiled2dMapTileInfo(boundsHint, x, y, t, zoomIdentifier, /*zoomLevel*/ 0);
}

static Tiled2dMapTileFadeInfo crossfadeTileFadeInfo(float legacyAlpha,
                                                    float baseAlpha,
                                                    float overlayAlpha,
                                                    Tiled2dMapTileFadeDebugRole debugRole,
                                                    int32_t debugCurrentZoomLevelIdentifier) {
    Tiled2dMapTileFadeInfo fadeInfo;
    fadeInfo.startAlpha = legacyAlpha;
    fadeInfo.targetAlpha = legacyAlpha;
    fadeInfo.useBaseOverlayAlpha = true;
    fadeInfo.baseStartAlpha = baseAlpha;
    fadeInfo.baseTargetAlpha = baseAlpha;
    fadeInfo.overlayStartAlpha = overlayAlpha;
    fadeInfo.overlayTargetAlpha = overlayAlpha;
    fadeInfo.debugRole = debugRole;
    fadeInfo.debugCurrentZoomLevelIdentifier = debugCurrentZoomLevelIdentifier;
    return fadeInfo;
}

// The pyramid subdivides a tile once its screen-space precision metric passes 1.0 (in 2d via the
// equivalent precisionMetricFor2dZoomLevel), so a tile is current from roughly the start metric of
// its zoom level pair (0.5 for power-of-two pyramids) until 1.0. Fading over this range keeps the
// crossfade in sync with the actual level switches, per tile, in both 2d and 3d.
static float crossfadeAlphaForPrecisionMetric(const std::vector<Tiled2dMapZoomLevelInfo> &zoomLevelInfos,
                                              int32_t previousZoomLevelIdentifier,
                                              int32_t currentZoomLevelIdentifier,
                                              double precisionMetric) {
    double startMetric = 0.5;
    const auto previousZoomLevelInfo = zoomLevelInfoForIdentifier(zoomLevelInfos, previousZoomLevelIdentifier);
    const auto currentZoomLevelInfo = zoomLevelInfoForIdentifier(zoomLevelInfos, currentZoomLevelIdentifier);
    if (previousZoomLevelInfo && currentZoomLevelInfo) {
        startMetric = precisionStartMetricForZoomLevelPair(*previousZoomLevelInfo, *currentZoomLevelInfo);
    }

    if (!std::isfinite(precisionMetric) || !std::isfinite(startMetric) || startMetric >= 1.0) {
        return 1.0f;
    }

    return static_cast<float>(std::clamp((precisionMetric - startMetric) / (1.0 - startMetric), 0.0, 1.0));
}

bool Tiled2dMapRasterSource::shouldRetainTileAfterReplacementReady(const Tiled2dMapTileInfo &tileInfo) const {
    if (!crossfadeDrawPreviousLayers || !forceDrawPreviousLayers) {
        return false;
    }

    // Keep crossfade fallback tiles for the whole previous-layer window; updateZoomLevelFades draws
    // them opaquely beneath their fading children.
    return isForcedPreviousLayer(zoomLevelInfos, zoomInfo, forceDrawPreviousLayers, currentZoomLevelIdentifier,
                                 tileInfo.zoomIdentifier);
}

void Tiled2dMapRasterSource::notifyTilesUpdates() {
    // Several sources (a vector layer's raster sub-sources and its raster-dem source) notify the
    // same listener mailbox: key the replacement by source so one source's pending notification is
    // never dropped in favour of another source's.
    const auto layerName = layerConfig->getLayerName();
    // Loading tiles first: the listener then sees an uncovered area as still loading, not as final.
    notifyLoadingTiles();
    rasterLayerActor.message(MailboxDuplicationStrategy::replaceNewest,
                             MFN(&Tiled2dMapRasterSourceListener::onTilesUpdated).withDuplicationKey(const_hash(layerName)),
                             layerName, getCurrentTiles());
}

void Tiled2dMapRasterSource::notifyLoadingTiles() {
    std::vector<Tiled2dMapTileInfo> loading;
    for (const auto &tile : currentVisibleTiles) {
        if (currentTiles.count(tile) != 0 || notFoundTiles.count(tile) != 0) continue;
        const bool failed = std::any_of(errorTiles.begin(), errorTiles.end(),
                                        [&tile](const auto &errors) { return errors.second.count(tile) != 0; });
        if (!failed) loading.push_back(tile);
    }
    std::sort(loading.begin(), loading.end());
    size_t hash = loading.size();
    for (const auto &tile : loading) {
        hash ^= std::hash<Tiled2dMapTileInfo>{}(tile) + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    }
    if (lastLoadingTilesHash == hash) return;
    lastLoadingTilesHash = hash;
    std::vector<::RectCoord> bounds;
    bounds.reserve(loading.size());
    for (const auto &tile : loading) bounds.push_back(tile.bounds);
    const auto layerName = layerConfig->getLayerName();
    rasterLayerActor.message(MailboxDuplicationStrategy::replaceNewest,
                             MFN(&Tiled2dMapRasterSourceListener::onLoadingTilesUpdated)
                                 .withDuplicationKey(const_hash(layerName + "/loading")),
                             layerName, std::move(bounds));
}

VectorSet<Tiled2dMapRasterTileInfo> Tiled2dMapRasterSource::getCurrentTiles() {
    VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos;
    currentTileInfos.reserve(currentTiles.size());
    for (auto it = currentTiles.begin(); it != currentTiles.end(); it++) {
        const auto& [tileInfo, tileWrapper] = *it;
        auto fadeInfoIt = zoomLevelFadeInfos.find(tileInfo);
        auto zoomLevelFadeInfo = fadeInfoIt != zoomLevelFadeInfos.end() ? fadeInfoIt->second : Tiled2dMapTileFadeInfo{};
        zoomLevelFadeInfo.debugCurrentZoomLevelIdentifier = currentZoomLevelIdentifier;
        currentTileInfos.insertUnique(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(std::move(tileInfo), (size_t)tileWrapper.result.get()), std::move(tileWrapper.result), std::move(tileWrapper.masks), std::move(tileWrapper.state), tileWrapper.tessellationFactor, nullptr, nullptr, zoomLevelFadeInfo));
    }

    return currentTileInfos;
}

void Tiled2dMapRasterSource::updateZoomLevelFades() {
    zoomLevelFadeInfos.clear();

    if (!crossfadeDrawPreviousLayers || !forceDrawPreviousLayers || currentTiles.empty()) {
        return;
    }

    std::vector<int32_t> coarserZoomLevels;
    for (const auto &[tileInfo, wrapper] : currentTiles) {
        if (tileInfo.zoomIdentifier <= currentZoomLevelIdentifier &&
            (coarserZoomLevels.empty() || coarserZoomLevels.back() != tileInfo.zoomIdentifier)) {
            coarserZoomLevels.push_back(tileInfo.zoomIdentifier);
        }
    }

    // Tiles finer than the current zoom level linger while zooming out (until their coarser replacement
    // is ready). Without an explicit fade entry they would render with the default, fully opaque fade,
    // flashing back on right after having faded out. Keep them invisible once a ready coarser tile
    // covers them, and opaque only as a hole-filling backup while it does not.
    for (const auto &finerTileEntry : currentTiles) {
        const auto &finerTileInfo = finerTileEntry.first;
        if (finerTileInfo.zoomIdentifier <= currentZoomLevelIdentifier) {
            continue;
        }

        bool coveredByReadyCoarserTile = false;
        for (const int32_t coarserZoom : coarserZoomLevels) {
            const auto [scaleX, scaleY] = childTileScale(zoomLevelInfos, finerTileInfo.zoomIdentifier, coarserZoom);
            if (scaleX <= 0 || scaleY <= 0) {
                continue;
            }
            const auto ancestor = tileLookupKey(finerTileInfo.bounds, finerTileInfo.x / scaleX, finerTileInfo.y / scaleY,
                                                finerTileInfo.t, coarserZoom);
            if (currentTiles.count(ancestor) != 0 && readyTiles.count(ancestor) != 0) {
                coveredByReadyCoarserTile = true;
                break;
            }
        }

        zoomLevelFadeInfos[finerTileInfo] = coveredByReadyCoarserTile
            ? crossfadeTileFadeInfo(0.0f, 0.0f, 0.0f,
                                    Tiled2dMapTileFadeDebugRole::PendingCrossfade, currentZoomLevelIdentifier)
            : crossfadeTileFadeInfo(1.0f, 1.0f, 0.0f,
                                    Tiled2dMapTileFadeDebugRole::FallbackBackup, currentZoomLevelIdentifier);
    }

    for (const auto &previousTileEntry : currentTiles) {
        const auto &previousTileInfo = previousTileEntry.first;
        const bool forceDrawPreviousLayer = isForcedPreviousLayer(zoomLevelInfos, zoomInfo, forceDrawPreviousLayers,
                                                                  currentZoomLevelIdentifier, previousTileInfo.zoomIdentifier);
        if (!forceDrawPreviousLayer || readyTiles.count(previousTileInfo) == 0) {
            continue;
        }

        const auto [scaleX, scaleY] = childTileScale(zoomLevelInfos, currentZoomLevelIdentifier, previousTileInfo.zoomIdentifier);

        std::vector<std::pair<Tiled2dMapTileInfo, double>> currentChildren;
        if (scaleX > 0 && scaleY > 0) {
            currentChildren.reserve((size_t)scaleX * (size_t)scaleY);
            for (int dx = 0; dx < scaleX; ++dx) {
                for (int dy = 0; dy < scaleY; ++dy) {
                    const auto childKey = tileLookupKey(previousTileInfo.bounds, previousTileInfo.x * scaleX + dx,
                                                        previousTileInfo.y * scaleY + dy, previousTileInfo.t,
                                                        currentZoomLevelIdentifier);
                    const auto childEntry = currentTiles.find(childKey);
                    if (childEntry == currentTiles.end()) {
                        continue;
                    }
                    currentChildren.emplace_back(childEntry->first, childEntry->second.precisionMetric);
                }
            }
        }

        if (currentChildren.empty()) {
            zoomLevelFadeInfos[previousTileInfo] =
                crossfadeTileFadeInfo(1.0f, 1.0f, 0.0f,
                                      Tiled2dMapTileFadeDebugRole::FallbackBackup, currentZoomLevelIdentifier);
            continue;
        }

        zoomLevelFadeInfos[previousTileInfo] =
            crossfadeTileFadeInfo(1.0f, 1.0f, 0.0f,
                                  Tiled2dMapTileFadeDebugRole::FallbackCrossfade, currentZoomLevelIdentifier);
        for (const auto &[childTileInfo, childPrecisionMetric] : currentChildren) {
            // The opaque parent covers pending children; they must not hide already fading siblings.
            if (readyTiles.count(childTileInfo) == 0) {
                zoomLevelFadeInfos[childTileInfo] =
                    crossfadeTileFadeInfo(0.0f, 0.0f, 0.0f,
                                          Tiled2dMapTileFadeDebugRole::PendingCrossfade, currentZoomLevelIdentifier);
                continue;
            }
            const float childAlpha = crossfadeAlphaForPrecisionMetric(zoomLevelInfos, previousTileInfo.zoomIdentifier,
                                                                      currentZoomLevelIdentifier, childPrecisionMetric);
            zoomLevelFadeInfos[childTileInfo] =
                crossfadeTileFadeInfo(childAlpha, 0.0f, childAlpha,
                                      Tiled2dMapTileFadeDebugRole::CurrentCrossfade, currentZoomLevelIdentifier);
        }
    }
}

template class Tiled2dMapSource<std::shared_ptr<TextureLoaderResult>, std::shared_ptr<::TextureHolderInterface>>;
