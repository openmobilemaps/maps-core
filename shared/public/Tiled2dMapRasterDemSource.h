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

#include "Tiled2dMapElevationProvider.h"
#include "Tiled2dMapRasterSource.h"
#include <mutex>
#include <unordered_map>

// Raster source for "raster-dem" elevation tiles: in addition to the GPU texture, each
// tile retains CPU pixels for a CpuElevationGrid at load time (on the computation
// thread pool). The grid is delivered alongside the texture in Tiled2dMapRasterTileInfo.
class Tiled2dMapRasterDemSource : public Tiled2dMapRasterSource {
  public:
    Tiled2dMapRasterDemSource(const MapConfig &mapConfig,
                              const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                              const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                              const std::shared_ptr<SchedulerInterface> &scheduler,
                              const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                              const WeakActor<Tiled2dMapRasterSourceListener> &listener,
                              float screenDensityPpi,
                              std::string layerName,
                              const ::Vec3D &decodeFactors,
                              double decodeBaseShift,
                              std::shared_ptr<GraphicsObjectFactoryInterface> graphicsFactory = nullptr);

    VectorSet<Tiled2dMapRasterTileInfo> getCurrentTiles() override;

  protected:
    bool usesFlatZoomScaleOnGlobe() const override { return false; }
    // Terrain shape needs far less detail than the imagery draped on it: about one height sample
    // per seven pixels in each direction still keeps the silhouettes of ground-level views.
    double get3dPoseTexelsPerPixel() const override { return 0.15; }

    ::djinni::Future<std::shared_ptr<TextureLoaderResult>> loadDataAsync(Tiled2dMapTileInfo tile, size_t loaderIndex) override;

    bool hasExpensivePostLoadingTask() override { return true; }

    std::shared_ptr<::TextureHolderInterface> postLoadingTask(std::shared_ptr<TextureLoaderResult> loadedData,
                                                              Tiled2dMapTileInfo tile, uint64_t requestId, std::stop_token stopToken) override;

  private:
    const std::shared_ptr<GraphicsObjectFactoryInterface> graphicsFactory;
    const ::Vec3D decodeFactors;
    const double decodeBaseShift;

    // filled by postLoadingTask on computation threads, pruned on the actor thread
    std::unordered_map<Tiled2dMapTileInfo, std::shared_ptr<CpuElevationGrid>> cpuGrids;
    std::mutex cpuGridsMutex;
};
