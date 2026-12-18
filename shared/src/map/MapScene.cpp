/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "MapScene.h"
#include "ScopedMapInterface.h"
#include "LayerGroupInterface.h"
#include "CoordinateConversionHelper.h"
#include "DateHelper.h"
#include "DefaultTouchHandlerInterface.h"
#include "LambdaTask.h"
#include "LayerInterface.h"
#include "LayerReadyState.h"
#include "MapCallbackInterface.h"
#include "MapCameraInterface.h"
#include "MapReadyCallbackInterface.h"
#include "TouchInterface.h"
#include "TouchHandlerInternalAccess.h"
#include "IndexedLayer.h"
#include "RenderingCullMode.h"
#include "NetworkMonitorInterface.h"
#include "NetworkReloadListener.h"
#include "TerrainSource.h"
#include "Tiled2dMapLayer.h"
#include <stdexcept>
#include <thread>
#ifdef __EMSCRIPTEN__
    #include <emscripten/threading.h>
#endif

MapScene::MapScene(std::shared_ptr<SceneInterface> scene, const MapConfig &mapConfig,
                   const std::shared_ptr<::SchedulerInterface> &scheduler, float pixelDensity, bool is3D)
    : scene(scene), mapConfig(mapConfig), mapIs3d(is3D), scheduler(scheduler),
    conversionHelper(std::make_shared<CoordinateConversionHelper>(mapConfig.mapCoordinateSystem, !is3D))
    // TODO: Fix unnecessary vertical flip in MapCamera2d (and corresponding issues with rotation and orienation e.g. in the VectorLayer symbols)
    {
    // add default touch handler
    setTouchHandler(DefaultTouchHandlerInterface::create(scheduler, pixelDensity));

    // Do not initialize enable_shared_from_this with this temporary constructor reference.
    auto ptr = std::shared_ptr<MapInterface>(static_cast<MapInterface *>(this), [](MapInterface *) {});

    scheduler->setSchedulerGraphicsTaskCallbacks(std::dynamic_pointer_cast<SchedulerGraphicsTaskCallbacks>(ptr));

    // add default camera
    setCamera(MapCameraInterface::create(ptr, pixelDensity, is3D));

    if (is3D) {
        scene->getRenderingContext()->setCulling(RenderingCullMode::BACK);
    }
}

std::shared_ptr<::GraphicsObjectFactoryInterface> MapScene::getGraphicsObjectFactory() { return scene->getGraphicsFactory(); }

std::shared_ptr<::ShaderFactoryInterface> MapScene::getShaderFactory() { return scene->getShaderFactory(); }

std::shared_ptr<::SchedulerInterface> MapScene::getScheduler() { return scheduler; }

MapScene::~MapScene() {
    updates.destroy();
    if (networkMonitor) networkMonitor->removeListener(networkSubscription);
}

void MapScene::setNetworkMonitor(const std::shared_ptr<NetworkMonitorInterface> &monitor) {
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    if (networkMonitor == monitor) return;
    const auto generation = ++networkMonitorGeneration;
    if (networkMonitor) networkMonitor->removeListener(networkSubscription);
    networkSubscription = 0;
    networkMonitor = monitor;
    if (!monitor || !scheduler) return;

    const auto weakSelf = weak_from_this();
    const auto listener = std::make_shared<NetworkReloadListener>([weakSelf, generation, scheduler = scheduler] {
        scheduler->addTask(std::make_shared<LambdaTask>(
            TaskConfig("MapScene_networkReconnect", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [weakSelf, generation] {
                if (auto self = weakSelf.lock()) {
                    std::lock_guard<std::recursive_mutex> lock(self->layersMutex);
                    if (self->networkMonitorGeneration == generation) self->forceReload();
                }
            }));
    });
    networkSubscription = monitor->addListener(listener);
}

std::shared_ptr<NetworkMonitorInterface> MapScene::getNetworkMonitor() {
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    return networkMonitor;
}

std::shared_ptr<::RenderingContextInterface> MapScene::getRenderingContext() { return scene->getRenderingContext(); }

MapConfig MapScene::getMapConfig() { return mapConfig; }

std::shared_ptr<::CoordinateConversionHelperInterface> MapScene::getCoordinateConverterHelper() { return conversionHelper; }

void MapScene::setCallbackHandler(const std::shared_ptr<MapCallbackInterface> &callbackInterface) {
    scene->setCallbackHandler(shared_from_this());
    std::atomic_store(&callbackHandler, callbackInterface);
}

void MapScene::setReadyStateListener(const std::shared_ptr<MapReadyCallbackInterface> &listener) {
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        readyStateListener = listener;
        lastReadyState.reset();
    }
    if (listener) requestFrame();
}

void MapScene::setTerrainSource(const std::shared_ptr<TerrainSourceInterface> &source) {
    auto configured = std::dynamic_pointer_cast<TerrainSource>(source);
    if (source && !configured) throw std::invalid_argument("Use TerrainSourceInterface::create to create terrain sources");
    if (source && !mapIs3d) throw std::invalid_argument("Terrain sources require a 3D map");
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    if (!scheduler || terrainSource == configured) return;
    terrainSource = configured;
    const auto generation = ++terrainSourceGeneration;
    scheduler->addTask(std::make_shared<LambdaTask>(
        TaskConfig("MapScene_setTerrainSource", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
        [weakSelf = weak_from_this(), configured, generation] {
            const auto self = weakSelf.lock();
            if (!self) return;
            std::lock_guard<std::recursive_mutex> lock(self->layersMutex);
            if (!self->scheduler || self->terrainSourceGeneration != generation) return;
            if (self->terrainSourceLayer) {
                self->terrainSourceLayer->pause();
                self->terrainSourceLayer->onRemoved();
                self->terrainSourceLayer.reset();
            }
            if (configured) {
                self->terrainSourceLayer = configured->createAttachment();
                self->terrainSourceLayer->onAdded(self->scopedLayerMap(), 0);
                if (self->isResumed) self->terrainSourceLayer->resume();
                else self->terrainSourceLayer->pause();
            }
            self->appliedTerrainSourceGeneration = generation;
            self->invalidate();
        }));
    requestFrame();
}

void MapScene::setCamera(const std::shared_ptr<::MapCameraInterface> &camera) {
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    if (auto self = weak_from_this().lock(); self && scheduler) {
        scheduler->setSchedulerGraphicsTaskCallbacks(self);
    }
    if (terrainSourceLayer && this->camera) this->camera->removeListener(terrainSourceLayer);
    if (terrain) terrain->onCameraChanged(this->camera, camera);
    if (touchHandler && std::dynamic_pointer_cast<TouchInterface>(camera)) {
        auto prevCamera = std::dynamic_pointer_cast<TouchInterface>(scene->getCamera());
        if (prevCamera) {
            touchHandler->removeListener(prevCamera);
        }
        auto newCamera = std::dynamic_pointer_cast<TouchInterface>(camera);
        TouchHandlerInternalAccess::insert(touchHandler, newCamera, TouchHandlerInternalAccess::Priority::nativeCamera);
    }
    this->camera = camera;
    scene->setCamera(camera->asCameraInterface());
    if (terrainSourceLayer) {
        camera->addListener(terrainSourceLayer);
        scheduler->addTask(std::make_shared<LambdaTask>(
            TaskConfig("TerrainSource_cameraChanged", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
            [camera] { camera->notifyListenerBoundsChange(); }));
        requestFrame();
    }
}

std::shared_ptr<::MapCameraInterface> MapScene::getCamera() { return camera; }

void MapScene::setTouchHandler(const std::shared_ptr<::TouchHandlerInterface> &touchHandler) {
    auto currentCamera = std::dynamic_pointer_cast<TouchInterface>(scene->getCamera());
    if (this->touchHandler && currentCamera) {
        this->touchHandler->removeListener(currentCamera);
    }
    this->touchHandler = touchHandler;
    if (currentCamera) {
        // Match setCamera's ordering when a touch handler is replaced.
        TouchHandlerInternalAccess::insert(this->touchHandler, currentCamera,
                                           TouchHandlerInternalAccess::Priority::nativeCamera);
    }
}

std::shared_ptr<::TouchHandlerInterface> MapScene::getTouchHandler() { return touchHandler; }

void MapScene::setPerformanceLoggers(const std::vector<std::shared_ptr<::PerformanceLoggerInterface>> &performanceLoggers) {
    std::lock_guard<std::mutex> loggerLock(performanceLoggersMutex);
    this->performanceLoggers = performanceLoggers;
}

std::vector<std::shared_ptr<::PerformanceLoggerInterface>> MapScene::getPerformanceLoggers() {
    std::lock_guard<std::mutex> loggerLock(performanceLoggersMutex);
    return performanceLoggers;
}

std::vector<std::shared_ptr<LayerInterface>> MapScene::getLayers() {
    std::vector<std::shared_ptr<LayerInterface>> layersList;
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        for (const auto &l: layers) {
            layersList.emplace_back(l.second);
        }
    }
    return layersList;
};

std::vector<std::shared_ptr<IndexedLayerInterface>> MapScene::getLayersIndexed() {
    std::vector<std::shared_ptr<IndexedLayerInterface>> layersList;
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        for (const auto &l: layers) {
            layersList.emplace_back(std::make_shared<IndexedLayer>(l.first, l.second));
        }
    }
    return layersList;
}

void MapScene::addLayer(const std::shared_ptr<::LayerInterface> &layer) {
    if (!layer) throw std::invalid_argument("MapInterface::addLayer: layer must not be null");
    removeLayer(layer);
    {
        auto weakSelfPtr = weak_from_this();
        scheduler->addTask(
                std::make_shared<LambdaTask>(
                        TaskConfig("MapScene_addLayer", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                        [weakSelfPtr, layer] {
                            auto strongSelf = weakSelfPtr.lock();
                            if (!strongSelf) {
                                return;
                            }
                            int atIndex;
                            {
                                std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                                int topIndex = -1;
                                if (!strongSelf->layers.empty())
                                    topIndex = strongSelf->layers.rbegin()->first;
                                atIndex = topIndex + 1;
                            }

                            layer->onAdded(strongSelf->scopedLayerMap(), atIndex);

                            {
                                std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                                strongSelf->layers[atIndex] = layer;
                            }

                            if (strongSelf->isResumed) {
                                layer->resume();
                            }

                            strongSelf->invalidate();
                        }));
    }
}

void MapScene::insertLayerAt(const std::shared_ptr<LayerInterface> &layer, int32_t atIndex) {
    if (!layer) throw std::invalid_argument("MapInterface::insertLayerAt: layer must not be null");
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        if (layers.count(atIndex) > 0 && layers.at(atIndex) == layer) {
            return;
        }
    }
    removeLayer(layer);
    {
        auto weakSelfPtr = weak_from_this();
        scheduler->addTask(
                std::make_shared<LambdaTask>(
                        TaskConfig("MapScene_insertLayerAt", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                        [weakSelfPtr, layer, atIndex] {
                            auto strongSelf = weakSelfPtr.lock();
                            if (!strongSelf) {
                                return;
                            }

                            std::shared_ptr<LayerInterface> oldLayer;
                            {
                                std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                                oldLayer = strongSelf->layers.count(atIndex) > 0 ? strongSelf->layers[atIndex] : nullptr;
                            }

                            if (oldLayer == layer) {
                                return;
                            }

                            bool isResumed = strongSelf->isResumed;
                            if (oldLayer) {
                                if (isResumed) {
                                    oldLayer->pause();
                                }
                                oldLayer->onRemoved();
                            }

                            layer->onAdded(strongSelf->scopedLayerMap(), atIndex);

                            {
                                std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                                strongSelf->layers[atIndex] = layer;
                            }

                            if (isResumed) {
                                layer->resume();
                            }

                            strongSelf->invalidate();
                        }));
    }
};

void MapScene::insertLayerAbove(const std::shared_ptr<LayerInterface> &layer, const std::shared_ptr<LayerInterface> &above) {
    if (!layer) throw std::invalid_argument("MapInterface::insertLayerAbove: layer must not be null");
    if (!above) throw std::invalid_argument("MapInterface::insertLayerAbove: above must not be null");
    removeLayer(layer);

    auto weakSelfPtr = weak_from_this();
    scheduler->addTask(
            std::make_shared<LambdaTask>(
                    TaskConfig("MapScene_insertLayerAbove", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                    [weakSelfPtr, layer, above] {
                        auto strongSelf = weakSelfPtr.lock();
                        if (!strongSelf) {
                            return;
                        }

                        std::map<int, std::shared_ptr<LayerInterface>> newLayers;

                        int atIndex;
                        {
                            std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                            int targetIndex = -1;
                            for (const auto &[i, l]: strongSelf->layers) {
                                if (l == above) {
                                    targetIndex = i;
                                    break;
                                }
                            }
                            if (targetIndex < 0) {
                                throw std::invalid_argument("MapScene does not contain above layer");
                            }
                            for (auto iter = strongSelf->layers.rbegin(); iter != strongSelf->layers.rend(); iter++) {
                                newLayers[iter->first > targetIndex ? iter->first + 1 : iter->first] = iter->second;
                            }
                            atIndex = targetIndex + 1;
                            newLayers[atIndex] = layer;
                        }
                        layer->onAdded(strongSelf->scopedLayerMap(), atIndex);

                        {
                            std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                            strongSelf->layers = newLayers;
                        }

                        if (strongSelf->isResumed) {
                            layer->resume();
                        }

                        strongSelf->invalidate();
                    }));
};

void MapScene::insertLayerBelow(const std::shared_ptr<LayerInterface> &layer, const std::shared_ptr<LayerInterface> &below) {
    if (!layer) throw std::invalid_argument("MapInterface::insertLayerBelow: layer must not be null");
    if (!below) throw std::invalid_argument("MapInterface::insertLayerBelow: below must not be null");
    removeLayer(layer);

    std::weak_ptr<LayerInterface> newLayer = layer;
    auto weakSelfPtr = weak_from_this();
    scheduler->addTask(
            std::make_shared<LambdaTask>(
                    TaskConfig("MapScene_insertLayerBelow", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                    [weakSelfPtr, layer, below] {
                        auto strongSelf = weakSelfPtr.lock();
                        if (!strongSelf) {
                            return;
                        }

                        std::map<int, std::shared_ptr<LayerInterface>> newLayers;
                        int atIndex;
                        {
                            std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                            int targetIndex = -1;
                            for (const auto &[i, l]: strongSelf->layers) {
                                if (l == below) {
                                    targetIndex = i;
                                    break;
                                }
                            }
                            if (targetIndex < 0) {
                                throw std::invalid_argument("MapScene does not contain below layer");
                            }

                            for (auto iter = strongSelf->layers.rbegin(); iter != strongSelf->layers.rend(); iter++) {
                                newLayers[iter->first >= targetIndex ? iter->first + 1 : iter->first] = iter->second;
                            }
                            atIndex = targetIndex;
                            newLayers[targetIndex] = layer;
                        }

                        layer->onAdded(strongSelf->scopedLayerMap(), atIndex);

                        {
                            std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                            strongSelf->layers = newLayers;
                        }


                        if (strongSelf->isResumed) {
                            layer->resume();
                        }

                        strongSelf->invalidate();
                    }));
};

void MapScene::removeLayer(const std::shared_ptr<::LayerInterface> &layer) {
    if (!layer) throw std::invalid_argument("MapInterface::removeLayer: layer must not be null");
    {
        auto scheduler = this->scheduler;
        auto weakSelf = weak_from_this();
        if (scheduler) {
            scheduler->addTask(
                    std::make_shared<LambdaTask>(
                            TaskConfig("MapScene_removeLayer", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                            [weakSelf, layer] {
                                auto strongSelf = weakSelf.lock();
                                if (!strongSelf) {
                                    return;
                                }

                                {
                                    std::lock_guard<std::recursive_mutex> lock(strongSelf->layersMutex);
                                    int targetIndex = -1;
                                    for (const auto &[i, l]: strongSelf->layers) {
                                        if (l == layer) {
                                            targetIndex = i;
                                            break;
                                        }
                                    }
                                    if (targetIndex < 0) {
                                        return;
                                    }

                                    strongSelf->layers.erase(targetIndex);
                                }

                                if (strongSelf->isResumed) {
                                    layer->pause();
                                }
                                layer->onRemoved();

                                strongSelf->invalidate();
                            }));
        }
    }
}

void MapScene::setViewportSize(const ::Vec2I &size) {
    getRenderingContext()->setViewportSize(size);
    camera->asCameraInterface()->viewportSizeChanged();
}

void MapScene::setBackgroundColor(const Color &color) { getRenderingContext()->setBackgroundColor(color); }

std::shared_ptr<MapInterface> MapScene::scopedLayerMap() {
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    if (!layerMap) {
        layerMap = std::make_shared<ScopedMapInterface>(shared_from_this(), [weakSelf = weak_from_this()] {
            if (auto self = weakSelf.lock()) self->requestFrame();
        });
        terrain = std::make_shared<MapTerrain>(layerMap);
    }
    return layerMap;
}

void MapScene::invalidate() {
    allLayersInvalidated = true;
    requestFrame();
}

void MapScene::requestFrame() {
    if (auto handler = std::atomic_load(&callbackHandler)) {
        if (isInvalidated.test_and_set()) {
            return;
        }
        else {
            handler->invalidate();
        }
    }
}

void MapScene::resetIsInvalidated() {
    isInvalidated.clear();
}

void MapScene::prepare() {
    isInvalidated.clear();

    if (scheduler && scheduler->hasSeparateGraphicsInvocation()) {
        if (scheduler->runGraphicsTasks()) {
            requestFrame();
        }
    }

    if (!isResumed)
        return;

    if (updates.update()) requestFrame();

    auto const camera = this->camera;
    if (camera) {
        camera->update();
    }

    std::shared_ptr<MapReadyCallbackInterface> listener;
    auto readyState = LayerReadyState::READY;
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        if (allLayersInvalidated.exchange(false)) {
            for (const auto &[index, layer] : layers) {
                if (auto group = std::dynamic_pointer_cast<LayerGroupInterface>(layer)) group->invalidate();
            }
        }
        for (const auto &layer : layers) {
            layer.second->update();
        }

        needsCompute = false;

        scene->prepare();

        if (terrain) {
            for (const auto &renderPass : terrain->buildRenderPasses()) {
                scene->getRenderer()->addToRenderQueue(renderPass);
            }
        }

        for (const auto &layer : layers) {
            for (const auto &renderPass : layer.second->buildRenderPasses()) {
                scene->getRenderer()->addToRenderQueue(renderPass);
            }

            for (const auto &computePass : layer.second->buildComputePasses()) {
                scene->getRenderer()->addToComputeQueue(computePass);
                needsCompute = true;
            }
        }

        if (readyStateListener) {
            const auto state = getLayersReadyState();
            if (state != lastReadyState) {
                lastReadyState = state;
                readyState = state;
                listener = readyStateListener;
            }
        }
    }
    if (listener) listener->stateDidUpdate(readyState);
}

bool MapScene::getNeedsCompute() {
    return needsCompute;
}

void MapScene::compute() {
    scene->compute();
}

void MapScene::drawFrame() {
    scene->drawFrame(nullptr);
}

void MapScene::drawOffscreenFrame(const /*not-null*/ std::shared_ptr<::RenderTargetInterface> & target) {
    scene->drawFrame(target);
}

void MapScene::resume() {
    updates.resetClock();
    if (isResumed) {
        return;
    }

    scheduler->resume();

    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    for (const auto &layer : layers) {
        layer.second->resume();
    }
    if (terrainSourceLayer) terrainSourceLayer->resume();

    isResumed = true;
    // A request made while paused may already have been consumed by the host.
    // Resume must schedule a fresh frame for pending controller/graphics work.
    isInvalidated.clear();
    requestFrame();

    // TO_CHECK
    // WEBEXTRA - callback sometimes on wrong thread - ignoring them for now
    if (auto handler = std::atomic_load(&callbackHandler))
    {
        handler->onMapResumed();
    }
}

void MapScene::pause() {
    updates.resetClock();
    if (!isResumed) {
        return;
    }
    isResumed = false;

    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    for (const auto &layer : layers) {
        layer.second->pause();
    }
    if (terrainSourceLayer) terrainSourceLayer->pause();

    scheduler->pause();
}

void MapScene::destroy() {
    updates.destroy();
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    readyStateListener.reset();
    lastReadyState.reset();
    setNetworkMonitor(nullptr);
    ++terrainSourceGeneration;
    terrainSource.reset();
    if (terrainSourceLayer) {
        terrainSourceLayer->pause();
        terrainSourceLayer->onRemoved();
        terrainSourceLayer.reset();
    }
    for (const auto &layer : layers) {
        if (isResumed) {
            layer.second->pause();
        }
        layer.second->onRemoved();
    }
    layers.clear();
    if (terrain) terrain->clear();
    terrain.reset();
    layerMap.reset();

    scheduler->destroy();
    scheduler = nullptr;
    std::atomic_store(&callbackHandler, std::shared_ptr<MapCallbackInterface>{});
    if (!performanceLoggers.empty()) {
        std::lock_guard<std::mutex> loggerLock(performanceLoggersMutex);
        for (const auto &logger: performanceLoggers) {
            logger->resetData();
        }
        performanceLoggers.clear();
    }
}

void MapScene::drawReadyFrame(const ::RectCoord &bounds, float paddingPc, float timeout,
                              const std::shared_ptr<MapReadyCallbackInterface> &callbacks) {
    auto camera = getCamera();

    if (!callbacks || !camera) {
        return;
    }

    // for now we only support drawing a ready frame, therefore
    // we disable animations in the layers
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        for (const auto &layer: layers) {
            layer.second->enableAnimations(false);
        }
    }

    auto state = LayerReadyState::NOT_READY;

    invalidate();
    callbacks->stateDidUpdate(state);

    camera->moveToBoundingBox(bounds, paddingPc, false, std::nullopt, std::nullopt);
    camera->freeze(true);

    invalidate();
    callbacks->stateDidUpdate(state);

    auto timeoutTimestamp = DateHelper::currentTimeMillis() + (int64_t)(timeout * 1000);

    while (state == LayerReadyState::NOT_READY) {

#ifdef __APPLE__
        while(scheduler->runGraphicsTasks()) {
            continue;
            // ensure all graphics tasks are done by polling runGraphicsTasks()
        }
#endif

        auto now = DateHelper::currentTimeMillis();
        if (now > timeoutTimestamp) {
            state = LayerReadyState::TIMEOUT_ERROR;
        } else {
            state = getLayersReadyState();
        }

        // sleep for 0.05s to avoid starving main thread
        if (state == LayerReadyState::NOT_READY) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        callbacks->stateDidUpdate(state);
        invalidate();
    }
    // re-enable animations if the map scene is used not only for
    // drawReadyFrame
    camera->freeze(false);
    {
        std::lock_guard<std::recursive_mutex> lock(layersMutex);
        for (const auto &layer: layers) {
            layer.second->enableAnimations(true);
        }
    }
}

LayerReadyState MapScene::getLayersReadyState() {
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    if (terrainSourceGeneration != appliedTerrainSourceGeneration) return LayerReadyState::NOT_READY;
    if (terrain && terrain->hasPendingSource()) return LayerReadyState::NOT_READY;
    if (terrainSourceLayer) {
        const auto state = terrainSourceLayer->isReadyToRenderOffscreen();
        if (state != LayerReadyState::READY) return state;
    }

    for (const auto &layer : layers) {
        auto state = layer.second->isReadyToRenderOffscreen();
        if (state == LayerReadyState::READY) {
            continue;
        }

        return state;
    }

    return LayerReadyState::READY;
}

void MapScene::forceReload() {
    std::lock_guard<std::recursive_mutex> lock(layersMutex);
    if (terrainSourceLayer) terrainSourceLayer->forceReload();

    for (const auto &[index, layer] : layers) {
        layer->forceReload();
    }
}

void MapScene::requestGraphicsTaskExecution() {
    requestFrame();
}

bool MapScene::is3d() {
    return mapIs3d;
}
