/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapRasterDemSource.h"

Tiled2dMapRasterDemSource::Tiled2dMapRasterDemSource(const MapConfig &mapConfig,
                                                     const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                                     const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                                                     const std::shared_ptr<SchedulerInterface> &scheduler,
                                                     const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                                                     const WeakActor<Tiled2dMapRasterSourceListener> &listener,
                                                     float screenDensityPpi,
                                                     std::string layerName,
                                                     const ::Vec3D &decodeFactors,
                                                     double decodeBaseShift, std::shared_ptr<GraphicsObjectFactoryInterface> graphicsFactory)
    : Tiled2dMapRasterSource(mapConfig, layerConfig, conversionHelper, scheduler, loaders, listener, screenDensityPpi,
                             std::move(layerName))
    , graphicsFactory(std::move(graphicsFactory))
    , decodeFactors(decodeFactors)
    , decodeBaseShift(decodeBaseShift) {}

::djinni::Future<std::shared_ptr<TextureLoaderResult>> Tiled2dMapRasterDemSource::loadDataAsync(
    Tiled2dMapTileInfo tile, size_t loaderIndex) {
    const auto url = layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier);
    return loadElevationTexture(url, loaderIndex, graphicsFactory).then([](auto result) {
        return std::make_shared<TextureLoaderResult>(result.get());
    });
}

std::shared_ptr<::TextureHolderInterface> Tiled2dMapRasterDemSource::postLoadingTask(std::shared_ptr<TextureLoaderResult> loadedData,
                                                                                     Tiled2dMapTileInfo tile, uint64_t requestId, std::stop_token stopToken) {
    const auto textureHolder = Tiled2dMapRasterSource::postLoadingTask(loadedData, tile, requestId, stopToken);
    if (auto grid = Tiled2dMapElevationProvider::decodeGrid(textureHolder, decodeFactors, decodeBaseShift)) {
        // Decoding stays concurrent, but publication must be atomic with request invalidation.
        // A reload may supersede this request while decodeGrid is still running.
        auto actor = WeakActor<Tiled2dMapRasterDemSource>(
            mailbox, std::static_pointer_cast<Tiled2dMapRasterDemSource>(shared_from_this()));
        actor.syncAccess([&](auto) {
            if (isCurrentLoadingRequest(tile, requestId)) {
                std::lock_guard<std::mutex> lock(cpuGridsMutex);
                cpuGrids[tile] = std::move(grid);
            }
        });
    }
    return textureHolder;
}

VectorSet<Tiled2dMapRasterTileInfo> Tiled2dMapRasterDemSource::getCurrentTiles() {
    VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos;
    currentTileInfos.reserve(currentTiles.size());

    // only prune/copy cpuGrids under the lock; postLoadingTask (on other computation
    // threads) only needs to wait for this, not for the whole tile-list rebuild below
    std::unordered_map<Tiled2dMapTileInfo, std::shared_ptr<CpuElevationGrid>> gridsSnapshot;
    {
        std::lock_guard<std::mutex> lock(cpuGridsMutex);
        for (auto it = cpuGrids.begin(); it != cpuGrids.end();) {
            // Decoding publishes before didLoad finishes on the actor. Another tile's
            // notification must not discard that pending grid in between those steps.
            it = currentTiles.count(it->first) == 0 && currentlyLoading.count(it->first) == 0
                     ? cpuGrids.erase(it) : std::next(it);
        }
        gridsSnapshot = cpuGrids;
    }
    for (auto it = currentTiles.rbegin(); it != currentTiles.rend(); it++) {
        const auto &[tileInfo, tileWrapper] = *it;
        auto fadeInfoIt = zoomLevelFadeInfos.find(tileInfo);
        auto zoomLevelFadeInfo = fadeInfoIt != zoomLevelFadeInfos.end() ? fadeInfoIt->second : Tiled2dMapTileFadeInfo{};
        zoomLevelFadeInfo.debugCurrentZoomLevelIdentifier = currentZoomLevelIdentifier;
        const auto gridIt = gridsSnapshot.find(tileInfo);
        currentTileInfos.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(tileInfo, (size_t)tileWrapper.result.get()),
                                                         tileWrapper.result, tileWrapper.masks, tileWrapper.state,
                                                         tileWrapper.tessellationFactor, nullptr,
                                                         gridIt != gridsSnapshot.end() ? gridIt->second : nullptr,
                                                         zoomLevelFadeInfo));
    }
    return currentTileInfos;
}
