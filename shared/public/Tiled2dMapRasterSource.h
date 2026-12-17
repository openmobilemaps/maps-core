/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "LoaderInterface.h"
#include "MapConfig.h"
#include "TextureLoaderResult.h"
#include "GraphicsObjectFactoryInterface.h"
#include "Tiled2dMapRasterTileInfo.h"
#include "Tiled2dMapSource.h"
#include "Tiled2dMapRasterSourceListener.h"
#include "Tiled2dMapTileFadeInfo.h"

#include <cstdint>
#include <optional>
#include <unordered_map>

class Tiled2dMapRasterSource
    : public Tiled2dMapSource<std::shared_ptr<TextureLoaderResult>, std::shared_ptr<::TextureHolderInterface>> {
  public:
    Tiled2dMapRasterSource(const MapConfig &mapConfig,
                           const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                           const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                           const std::shared_ptr<SchedulerInterface> &scheduler,
                           const std::vector<std::shared_ptr<::LoaderInterface>> & loaders,
                           const WeakActor<Tiled2dMapRasterSourceListener> &listener,
                           float screenDensityPpi,
                           std::string layerName);

    virtual VectorSet<Tiled2dMapRasterTileInfo> getCurrentTiles();

    virtual void onVisibleBoundsChanged(const ::RectCoord &visibleBounds, int curT, double zoom) override;

    virtual void onCameraChange(const std::vector<float> &viewMatrix, const std::vector<float> &projectionMatrix,
                                const ::Vec3D &origin, float verticalFov, float horizontalFov, float width, float height,
                                float focusPointAltitude, const ::Coord &focusPointPosition, float zoom,
                                const std::optional<::Vec3D> &cameraPosition, ::MapCamera3dMode cameraMode) override;

    virtual void notifyTilesUpdates() override;
        
  protected:
    // Hash of the loading tiles last sent through onLoadingTilesUpdated.
    std::optional<size_t> lastLoadingTilesHash;
    void notifyLoadingTiles();

    bool usesFlatZoomScaleOnGlobe() const override { return true; }

    // A decoded RGBA texture with its mipmap chain.
    size_t poseCacheBytes(const std::shared_ptr<::TextureHolderInterface> &texture) const override {
        if (!texture) return 0;
        return static_cast<size_t>(std::max(0, texture->getTextureWidth())) * static_cast<size_t>(std::max(0, texture->getTextureHeight())) *
               4 * 4 / 3;
    }

    virtual void cancelLoad(Tiled2dMapTileInfo tile, size_t loaderIndex) override;
        
    virtual djinni::Future<std::shared_ptr<TextureLoaderResult>> loadDataAsync(Tiled2dMapTileInfo tile, size_t loaderIndex) override;
    virtual djinni::Future<std::shared_ptr<TextureLoaderResult>> getDataRefreshFuture(std::shared_ptr<TextureLoaderResult> loadedData) override;
    virtual bool isTileAvailableFromCache(Tiled2dMapTileInfo tile) const override;

    ::djinni::Future<TextureLoaderResult> loadElevationTexture(
        const std::string &url, size_t loaderIndex, const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory);

    virtual bool hasExpensivePostLoadingTask() override;

    virtual std::shared_ptr<::TextureHolderInterface> postLoadingTask(std::shared_ptr<TextureLoaderResult> loadedData,
                                                                      Tiled2dMapTileInfo tile, uint64_t requestId, std::stop_token stopToken) override;

    virtual bool shouldRetainLoadedTileUntilReplacementReady() const override;

    virtual bool shouldRetainTileAfterReplacementReady(const Tiled2dMapTileInfo &tileInfo) const override;

    virtual void updateZoomLevelFades() override;

  protected:
    const std::vector<std::shared_ptr<::LoaderInterface>> loaders;
        
    const WeakActor<Tiled2dMapRasterSourceListener> rasterLayerActor;
    const bool crossfadeDrawPreviousLayers;
    std::optional<double> lastCrossfadeZoomIdentifier;
    std::unordered_map<Tiled2dMapTileInfo, Tiled2dMapTileFadeInfo> zoomLevelFadeInfos;
};
