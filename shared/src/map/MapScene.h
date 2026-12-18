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

#include "LayerReadyState.h"
#include "MapConfig.h"
#include "MapUpdateDispatcher.h"
#include "MapInterface.h"
#include "MapTerrain.h"
#include "SchedulerGraphicsTaskCallbacks.h"
#include "Scene.h"
#include <atomic>
#include <map>
#include <mutex>
#include <optional>

class TerrainSource;
class Tiled2dMapLayer;

class MapScene : public MapUpdateAccess, public MapInterface, public MapTerrainAccess, public SceneCallbackInterface, public SchedulerGraphicsTaskCallbacks, public std::enable_shared_from_this<MapScene> {
  public:
    MapScene(std::shared_ptr<SceneInterface> scene, const MapConfig &mapConfig,
             const std::shared_ptr<::SchedulerInterface> &scheduler, float pixelDensity, bool is3D);

    ~MapScene() override;
    uint64_t addUpdateListener(const std::shared_ptr<MapUpdateListener> &listener) override { return updates.add(listener); }
    void removeUpdateListener(uint64_t token) override { updates.remove(token); }
    std::shared_ptr<MapTerrain> getMapTerrain() override { scopedLayerMap(); return terrain; }
    std::vector<int32_t> terrainLayerOrderFor(int32_t index) override { return {index}; }
    void requestUpdate() override { requestFrame(); }

    void setNetworkMonitor(const std::shared_ptr<NetworkMonitorInterface> &monitor) override;

    std::shared_ptr<NetworkMonitorInterface> getNetworkMonitor() override;

    virtual std::shared_ptr<::GraphicsObjectFactoryInterface> getGraphicsObjectFactory() override;

    virtual std::shared_ptr<::ShaderFactoryInterface> getShaderFactory() override;

    virtual std::shared_ptr<::SchedulerInterface> getScheduler() override;

    virtual std::shared_ptr<::RenderingContextInterface> getRenderingContext() override;

    virtual MapConfig getMapConfig() override;

    virtual std::shared_ptr<::CoordinateConversionHelperInterface> getCoordinateConverterHelper() override;

    virtual void setCallbackHandler(const std::shared_ptr<MapCallbackInterface> &callbackInterface) override;

    void setTerrainSource(const std::shared_ptr<TerrainSourceInterface> &source) override;

    virtual void setCamera(const std::shared_ptr<::MapCameraInterface> &camera) override;

    virtual std::shared_ptr<::MapCameraInterface> getCamera() override;

    virtual void setTouchHandler(const std::shared_ptr<::TouchHandlerInterface> &touchHandler) override;

    virtual std::shared_ptr<::TouchHandlerInterface> getTouchHandler() override;

    virtual void setPerformanceLoggers(const /*not-null*/ std::vector<std::shared_ptr<::PerformanceLoggerInterface>> & performanceLoggers) override;

    virtual /*not-null*/ std::vector<std::shared_ptr<::PerformanceLoggerInterface>> getPerformanceLoggers() override;

    virtual std::vector<std::shared_ptr<LayerInterface>> getLayers() override;

    std::vector<std::shared_ptr<IndexedLayerInterface>> getLayersIndexed() override;

    void setReadyStateListener(const std::shared_ptr<MapReadyCallbackInterface> &listener) override;

    virtual void addLayer(const std::shared_ptr<::LayerInterface> &layer) override;

    virtual void insertLayerAt(const std::shared_ptr<LayerInterface> &layer, int32_t atIndex) override;

    virtual void insertLayerAbove(const std::shared_ptr<LayerInterface> &layer,
                                  const std::shared_ptr<LayerInterface> &above) override;

    virtual void insertLayerBelow(const std::shared_ptr<LayerInterface> &layer,
                                  const std::shared_ptr<LayerInterface> &below) override;

    virtual void removeLayer(const std::shared_ptr<::LayerInterface> &layer) override;

    bool is3d() override;

    virtual void setViewportSize(const ::Vec2I &size) override;

    virtual void setBackgroundColor(const Color &color) override;

    virtual void invalidate() override;

    virtual void resetIsInvalidated() override;

    virtual void drawFrame() override;

    virtual void prepare() override;

    virtual bool getNeedsCompute() override;

    virtual void drawOffscreenFrame(const /*not-null*/ std::shared_ptr<::RenderTargetInterface> & target) override;

    virtual void compute() override;

    virtual void resume() override;

    virtual void pause() override;

    virtual void destroy() override;

    virtual void drawReadyFrame(const ::RectCoord &bounds, float paddingPc, float timeout,
                                const std::shared_ptr<MapReadyCallbackInterface> &callbacks) override;

    virtual void forceReload() override;

    virtual void requestGraphicsTaskExecution() override;

  private:
    LayerReadyState getLayersReadyState();
    std::shared_ptr<MapInterface> scopedLayerMap();
    // Keep the adapter alive for layers that retain only a weak map reference. Cleared by destroy().
    std::shared_ptr<MapInterface> layerMap;
    std::shared_ptr<MapTerrain> terrain;
    std::shared_ptr<TerrainSource> terrainSource;
    std::shared_ptr<Tiled2dMapLayer> terrainSourceLayer;
    uint64_t terrainSourceGeneration = 0;
    uint64_t appliedTerrainSourceGeneration = 0;
    void requestFrame();

  private:
    MapUpdateDispatcher updates;
    const MapConfig mapConfig;

    std::shared_ptr<MapCallbackInterface> callbackHandler;
    std::shared_ptr<MapReadyCallbackInterface> readyStateListener;
    std::optional<LayerReadyState> lastReadyState;

    std::shared_ptr<SchedulerInterface> scheduler;

    std::shared_ptr<SceneInterface> scene;

    std::shared_ptr<MapCameraInterface> camera;

    std::recursive_mutex layersMutex;
    std::shared_ptr<NetworkMonitorInterface> networkMonitor;
    int64_t networkSubscription = 0;
    uint64_t networkMonitorGeneration = 0;
    bool needsCompute = false;
    std::atomic<bool> allLayersInvalidated{true};
    std::map<int, std::shared_ptr<LayerInterface>> layers;

    std::shared_ptr<TouchHandlerInterface> touchHandler;

    std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;

    bool isResumed = false;
    std::atomic_flag isInvalidated = ATOMIC_FLAG_INIT;
    bool mapIs3d = false;

    std::mutex performanceLoggersMutex;
    std::vector<std::shared_ptr<PerformanceLoggerInterface>> performanceLoggers;
};
