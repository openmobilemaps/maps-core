#pragma once

#include "MapInterface.h"
#include "MapTerrain.h"
#include "MapConfig.h"
#include "MapReadyCallbackInterface.h"
#include "LayerReadyState.h"
#include <functional>

// The owning scene/group retains this adapter, so its backing map must stay weak.
// After expiry, mutations do nothing and resource/list queries return empty. Immutable
// configuration remains available; readiness requests complete with ERROR.
class ScopedMapInterface final : public MapInterface, public MapTerrainAccess {
public:
    ScopedMapInterface(std::shared_ptr<MapInterface> map, std::function<void()> onInvalidate,
                       const std::shared_ptr<TouchHandlerInterface> &touchHandler = nullptr,
                       std::optional<int32_t> parentLayerIndex = std::nullopt)
        : map(map), config(map->getMapConfig()), threeDimensional(map->is3d()), onInvalidate(std::move(onInvalidate)),
          hasScopedTouchHandler(touchHandler != nullptr), touchHandler(touchHandler), parentLayerIndex(parentLayerIndex) {}
    std::shared_ptr<MapTerrain> getMapTerrain() override {
        if (auto owner = map.lock()) return terrainForMap(owner);
        return nullptr;
    }
    std::vector<int32_t> terrainLayerOrderFor(int32_t index) override {
        if (auto owner = map.lock()) {
            if (parentLayerIndex) {
                auto order = terrainLayerOrderForMap(owner, *parentLayerIndex);
                order.push_back(index);
                return order;
            }
            return terrainLayerOrderForMap(owner, index);
        }
        return {index};
    }
    void setCallbackHandler(const std::shared_ptr<MapCallbackInterface> &callbackInterface) override { if (auto owner = map.lock()) owner->setCallbackHandler(callbackInterface); }
    std::shared_ptr<GraphicsObjectFactoryInterface> getGraphicsObjectFactory() override { if (auto owner = map.lock()) return owner->getGraphicsObjectFactory(); return {}; }
    std::shared_ptr<ShaderFactoryInterface> getShaderFactory() override { if (auto owner = map.lock()) return owner->getShaderFactory(); return {}; }
    std::shared_ptr<SchedulerInterface> getScheduler() override { if (auto owner = map.lock()) return owner->getScheduler(); return {}; }
    void setNetworkMonitor(const std::shared_ptr<NetworkMonitorInterface> &monitor) override { if (auto owner = map.lock()) owner->setNetworkMonitor(monitor); }
    std::shared_ptr<NetworkMonitorInterface> getNetworkMonitor() override { if (auto owner = map.lock()) return owner->getNetworkMonitor(); return {}; }
    std::shared_ptr<RenderingContextInterface> getRenderingContext() override { if (auto owner = map.lock()) return owner->getRenderingContext(); return {}; }
    MapConfig getMapConfig() override { return config; }
    std::shared_ptr<CoordinateConversionHelperInterface> getCoordinateConverterHelper() override { if (auto owner = map.lock()) return owner->getCoordinateConverterHelper(); return {}; }
    void setTerrainSource(const std::shared_ptr<TerrainSourceInterface> &source) override { if (auto owner = map.lock()) owner->setTerrainSource(source); }
    void setCamera(const std::shared_ptr<MapCameraInterface> &camera) override { if (auto owner = map.lock()) owner->setCamera(camera); }
    std::shared_ptr<MapCameraInterface> getCamera() override { if (auto owner = map.lock()) return owner->getCamera(); return {}; }
    void setTouchHandler(const std::shared_ptr<TouchHandlerInterface> &touchHandler) override { if (auto owner = map.lock()) owner->setTouchHandler(touchHandler); }
    std::shared_ptr<TouchHandlerInterface> getTouchHandler() override { if (auto owner = map.lock()) return hasScopedTouchHandler ? touchHandler.lock() : owner->getTouchHandler(); return {}; }
    void setPerformanceLoggers(const std::vector<std::shared_ptr<PerformanceLoggerInterface>> &performanceLoggers) override { if (auto owner = map.lock()) owner->setPerformanceLoggers(performanceLoggers); }
    std::vector<std::shared_ptr<PerformanceLoggerInterface>> getPerformanceLoggers() override { if (auto owner = map.lock()) return owner->getPerformanceLoggers(); return {}; }
    std::vector<std::shared_ptr<LayerInterface>> getLayers() override { if (auto owner = map.lock()) return owner->getLayers(); return {}; }
    std::vector<std::shared_ptr<IndexedLayerInterface>> getLayersIndexed() override { if (auto owner = map.lock()) return owner->getLayersIndexed(); return {}; }
    void setReadyStateListener(const std::shared_ptr<MapReadyCallbackInterface> &listener) override { if (auto owner = map.lock()) owner->setReadyStateListener(listener); else if (listener) listener->stateDidUpdate(LayerReadyState::ERROR); }
    void addLayer(const std::shared_ptr<LayerInterface> &layer) override { if (auto owner = map.lock()) owner->addLayer(layer); }
    void insertLayerAt(const std::shared_ptr<LayerInterface> &layer, int32_t atIndex) override { if (auto owner = map.lock()) owner->insertLayerAt(layer, atIndex); }
    void insertLayerAbove(const std::shared_ptr<LayerInterface> &layer, const std::shared_ptr<LayerInterface> &above) override { if (auto owner = map.lock()) owner->insertLayerAbove(layer, above); }
    void insertLayerBelow(const std::shared_ptr<LayerInterface> &layer, const std::shared_ptr<LayerInterface> &below) override { if (auto owner = map.lock()) owner->insertLayerBelow(layer, below); }
    void removeLayer(const std::shared_ptr<LayerInterface> &layer) override { if (auto owner = map.lock()) owner->removeLayer(layer); }
    void setViewportSize(const ::Vec2I &size) override { if (auto owner = map.lock()) owner->setViewportSize(size); }
    void setBackgroundColor(const ::Color &color) override { if (auto owner = map.lock()) owner->setBackgroundColor(color); }
    bool is3d() override { return threeDimensional; }
    void invalidate() override { if (auto owner = map.lock()) onInvalidate(); }
    void resetIsInvalidated() override { if (auto owner = map.lock()) owner->resetIsInvalidated(); }
    void prepare() override { if (auto owner = map.lock()) owner->prepare(); }
    bool getNeedsCompute() override { if (auto owner = map.lock()) return owner->getNeedsCompute(); return {}; }
    void drawOffscreenFrame(const std::shared_ptr<RenderTargetInterface> &target) override { if (auto owner = map.lock()) owner->drawOffscreenFrame(target); }
    void drawFrame() override { if (auto owner = map.lock()) owner->drawFrame(); }
    void compute() override { if (auto owner = map.lock()) owner->compute(); }
    void resume() override { if (auto owner = map.lock()) owner->resume(); }
    void pause() override { if (auto owner = map.lock()) owner->pause(); }
    void destroy() override { if (auto owner = map.lock()) owner->destroy(); }
    void drawReadyFrame(const ::RectCoord &bounds, float paddingPc, float timeout, const std::shared_ptr<MapReadyCallbackInterface> &callbacks) override { if (auto owner = map.lock()) owner->drawReadyFrame(bounds, paddingPc, timeout, callbacks); else if (callbacks) callbacks->stateDidUpdate(LayerReadyState::ERROR); }
    void forceReload() override { if (auto owner = map.lock()) owner->forceReload(); }
private:
    std::weak_ptr<MapInterface> map;
    const MapConfig config;
    const bool threeDimensional;
    std::function<void()> onInvalidate;
    const bool hasScopedTouchHandler;
    std::weak_ptr<TouchHandlerInterface> touchHandler;
    const std::optional<int32_t> parentLayerIndex;
};
