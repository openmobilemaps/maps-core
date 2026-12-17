/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonLayer.h"
#include "ColorShaderInterface.h"
#include "GraphicsObjectInterface.h"
#include "LambdaTask.h"
#include "MapCameraInterface.h"
#include "MapInterface.h"
#include "PolygonHelper.h"
#include "RenderObject.h"
#include "RenderPass.h"
#include <algorithm>
#include <map>
#include "PolygonCompare.h"

PolygonLayer::PolygonLayer()
    : isHidden(false) {}

void PolygonLayer::setPolygons(const std::vector<PolygonInfo> &polygons, const Vec3D & origin) {
    clear();
    for (auto const &polygon : polygons) {
        add(polygon);
    }
    generateRenderPasses();
    if (mapInterface)
        mapInterface->invalidate();
}

std::vector<PolygonInfo> PolygonLayer::getPolygons() {
    std::vector<PolygonInfo> polygons;
    if (!mapInterface) {
        std::lock_guard<std::recursive_mutex> lock(addingQueueMutex);
        for (auto const &polygon : addingQueue) {
            polygons.push_back(polygon);
        }
        return polygons;
    }
    std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
    for (auto const &ps : this->polygons) {
        for (auto &p : ps.second) {
            polygons.push_back(p.first);
        }
    }

    return polygons;
}

void PolygonLayer::remove(const PolygonInfo &polygon) {
    auto equal = std::equal_to<PolygonInfo>();
    auto mapInterface = this->mapInterface;
    if (!mapInterface) {
        std::lock_guard<std::recursive_mutex> lock(addingQueueMutex);
        addingQueue.erase(std::remove_if(addingQueue.begin(), addingQueue.end(), [&](const auto &p) { return equal(p, polygon); }),
                          addingQueue.end());
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(polygonsMutex);

        std::vector<std::shared_ptr<Polygon2dLayerObject>> polygonsToClear;
        for (auto pit = polygons.begin(); pit != polygons.end(); pit++) {
            if (pit->first == polygon.identifier) {
                for (auto it = pit->second.begin(); it != pit->second.end(); ++it) {
                    if (equal(it->first, polygon)) {
                        polygonsToClear.push_back(it->second);
                        pit->second.erase(it);
                        break;
                    }
                }
            }
        }

        auto scheduler = mapInterface->getScheduler();
        if (scheduler) {
            scheduler->addTask(std::make_shared<LambdaTask>(
                    TaskConfig("PolygonLayer_clearPolygon", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                    [polygonsToClear] {
                        for (const auto polygon: polygonsToClear) {
                            polygon->getPolygonObject()->clear();
                        }
                    }));
        }
    }
    generateRenderPasses();
    mapInterface->invalidate();
}

void PolygonLayer::add(const PolygonInfo &polygon) { addAll({polygon}); }

void PolygonLayer::addAll(const std::vector<PolygonInfo> &polygons) {
    if (polygons.empty())
        return;

    auto lockSelfPtr = shared_from_this();
    auto mapInterface = lockSelfPtr ? lockSelfPtr->mapInterface : nullptr;
    auto objectFactory = mapInterface ? mapInterface->getGraphicsObjectFactory() : nullptr;
    auto shaderFactory = mapInterface ? mapInterface->getShaderFactory() : nullptr;
    auto scheduler = mapInterface ? mapInterface->getScheduler() : nullptr;
    if (!objectFactory || !shaderFactory || !scheduler) {
        std::lock_guard<std::recursive_mutex> lock(addingQueueMutex);
        for (const auto &polygon : polygons) {
            addingQueue.push_back(polygon);
        }
        return;
    }

    bool is3d = mapInterface->is3d();
    bool hardwareTessellationSupported = objectFactory->supportsHardwareTessellation();

    std::vector<std::shared_ptr<Polygon2dInterface>> polygonGraphicsObjects;

    {
        std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
        for (const auto &polygon: polygons) {
            std::shared_ptr<ColorShaderInterface> shader;
            if (!is3d) {
                shader = shaderFactory->createColorShader();
            } else if (hardwareTessellationSupported) {
                shader = shaderFactory->createPolygonTessellatedShader(true);
            } else {
                shader = shaderFactory->createUnitSphereColorShader();
            }

            std::shared_ptr<Polygon2dInterface> polygonGraphicsObject;
            if (is3d && hardwareTessellationSupported) {
                polygonGraphicsObject = objectFactory->createPolygonTessellated(shader->asShaderProgramInterface());
            } else {
                polygonGraphicsObject = objectFactory->createPolygon(shader->asShaderProgramInterface());
            }

            shader->asShaderProgramInterface()->setBlendMode(blendMode);

            auto polygonObject =
                    std::make_shared<Polygon2dLayerObject>(mapInterface->getCoordinateConverterHelper(), polygonGraphicsObject,
                                                           shader, is3d, hardwareTessellationSupported);

            polygonObject->setPolygon(polygon.coordinates);
            polygonObject->setColor(polygon.color);

            polygonGraphicsObjects.push_back(polygonGraphicsObject);
            this->polygons[polygon.identifier].push_back(std::make_pair(polygon, polygonObject));
        }
    }

    std::weak_ptr<PolygonLayer> weakSelfPtr = std::dynamic_pointer_cast<PolygonLayer>(shared_from_this());
    scheduler->addTask(
        std::make_shared<LambdaTask>(TaskConfig("PolygonLayer_setup_" + polygons[0].identifier + "_[" + std::to_string(polygons.size()) + "]", 0,
                                                TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                                     [weakSelfPtr, polygonGraphicsObjects] {
                                         auto selfPtr = weakSelfPtr.lock();
                                         if (selfPtr)
                                             selfPtr->setupPolygonObjects(polygonGraphicsObjects);
                                     }));

    generateRenderPasses();
    mapInterface->invalidate();
}

void PolygonLayer::setupPolygonObjects(const std::vector<std::shared_ptr<Polygon2dInterface>> &polygons) {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    for (const auto &polygonGraphicsObject : polygons) {
        if (!polygonGraphicsObject->asGraphicsObject()->isReady()) {
            polygonGraphicsObject->asGraphicsObject()->setup(renderingContext);
        }
    }
    if (mask && !mask->asGraphicsObject()->isReady()) {
        mask->asGraphicsObject()->setup(renderingContext);
    }
    mapInterface->invalidate();
}

void PolygonLayer::clear() {
    if (!mapInterface) {
        std::lock_guard<std::recursive_mutex> lock(addingQueueMutex);
        addingQueue.clear();
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
        auto scheduler = mapInterface->getScheduler();
        if (scheduler) {
            auto polygonsToClear = polygons;
            scheduler->addTask(std::make_shared<LambdaTask>(TaskConfig("PolygonLayer_clearLines", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS), [polygonsToClear]{
                for (const auto &polygon : polygonsToClear) {
                    for (const auto &p : polygon.second) {
                        p.second->getPolygonObject()->clear();
                    }
                }
            }));
        }
        polygons.clear();
        highlightedPolygon = std::nullopt;
        selectedPolygon = std::nullopt;
    }

    generateRenderPasses();
    if (mapInterface)
        mapInterface->invalidate();
}

void PolygonLayer::pause() {
    std::lock_guard<std::recursive_mutex> overlayLock(polygonsMutex);
    for (const auto &polygon : polygons) {
        for (auto &p : polygon.second) {
            p.second->getPolygonObject()->pause();
        }
    }
    if (mask) {
        mask->asGraphicsObject()->pause();
    }
}

void PolygonLayer::resume() {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }
    std::lock_guard<std::recursive_mutex> overlayLock(polygonsMutex);
    for (const auto &polygon : polygons) {
        for (auto &p : polygon.second) {
            std::get<1>(p)->getPolygonObject()->resume(renderingContext);
        }
    }
    if (mask) {
        if (!mask->asGraphicsObject()->isReady())
            mask->asGraphicsObject()->resume(renderingContext);
    }
}

std::shared_ptr<::LayerInterface> PolygonLayer::asLayerInterface() { return shared_from_this(); }

void PolygonLayer::generateRenderPasses() {
    auto lockSelfPtr = shared_from_this();
    if (!lockSelfPtr) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
    std::map<int, std::vector<std::shared_ptr<RenderObjectInterface>>> renderPassObjectMap;
    for (auto const &p : polygons) {
        for (auto const &object : p.second) {
            for (auto config : object.second->getRenderConfig()) {
                renderPassObjectMap[renderPassIndex].push_back(
                    std::make_shared<RenderObject>(config->getGraphicsObject(), config->getMaskingObject()));
            }
        }
    }
    std::vector<std::shared_ptr<RenderPassInterface>> newRenderPasses;
    for (const auto &passEntry : renderPassObjectMap) {
        std::shared_ptr<RenderPass> renderPass =
            std::make_shared<RenderPass>(RenderPassConfig(passEntry.first, false, renderTarget, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none), passEntry.second, mask);
        newRenderPasses.push_back(renderPass);
    }
    {
        std::lock_guard<std::recursive_mutex> overlayLock(renderPassMutex);
        renderPasses = newRenderPasses;
    }
}

void PolygonLayer::update() {
    auto mapInterface = this->mapInterface;
    if (mapInterface && mask) {
        if (!mask->asGraphicsObject()->isReady())
            mask->asGraphicsObject()->setup(mapInterface->getRenderingContext());
    }
}

std::vector<std::shared_ptr<::RenderPassInterface>> PolygonLayer::buildRenderPasses() {
    if (isHidden) {
        return {};
    } else {
        std::lock_guard<std::recursive_mutex> overlayLock(renderPassMutex);
        return renderPasses;
    }
}

void PolygonLayer::onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t layerIndex) {
    this->mapInterface = mapInterface;
    {
        std::lock_guard<std::recursive_mutex> lock(addingQueueMutex);
        for (auto const &polygon : addingQueue) {
            add(polygon);
        }
        addingQueue.clear();
    }
    if (isLayerClickable) {
        mapInterface->getTouchHandler()->insertListener(shared_from_this(), layerIndex);
    }
}

void PolygonLayer::onRemoved() {
    {
        std::lock_guard<std::recursive_mutex> lock(addingQueueMutex);
        addingQueue.clear();
    }

    if (mapInterface && isLayerClickable)
        mapInterface->getTouchHandler()->removeListener(shared_from_this());
    mapInterface = nullptr;
}

void PolygonLayer::setCallbackHandler(const std::shared_ptr<PolygonLayerCallbackInterface> &handler) { callbackHandler = handler; }

void PolygonLayer::hide() {
    if (isHidden.exchange(true)) {
        return;
    }
    if (mapInterface)
        mapInterface->invalidate();
}

void PolygonLayer::show() {
    if (!isHidden.exchange(false)) {
        return;
    }
    if (mapInterface)
        mapInterface->invalidate();
}

void PolygonLayer::resetSelection() {
    if (selectedPolygon) {
        for (auto &p : polygons[selectedPolygon->identifier]) {
            p.second->setColor(p.first.color);
        }

        selectedPolygon = std::nullopt;

        if (mapInterface) {
            mapInterface->invalidate();
        }
    }
}

bool PolygonLayer::onTouchDown(const ::Vec2F &posScreen) {
    const auto handler = callbackHandler;
    if (!handler) {
        return false;
    }

    auto point = mapInterface->getCamera()->coordFromScreenPosition(posScreen);

    std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
    for (auto const &polygon : polygons) {
        for (auto &p : polygon.second) {
            if (PolygonHelper::pointInside(p.first, point, mapInterface->getCoordinateConverterHelper())) {
                highlightedPolygon = p.first;
                break;
            }
        }

        if (highlightedPolygon) {
            for (auto &p : polygon.second) {
                p.second->setColor(p.first.highlightColor);
            }

            if (selectedPolygon && ((*selectedPolygon).identifier != (*highlightedPolygon).identifier)) {
                for (auto &p : polygons[selectedPolygon->identifier]) {
                    p.second->setColor(p.first.color);
                }

                selectedPolygon = std::nullopt;
            }

            mapInterface->invalidate();
        }
    }
    return false;
}

void PolygonLayer::clearTouch() {
    if (highlightedPolygon) {
        {
            std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
            for (auto &p : polygons[highlightedPolygon->identifier]) {
                p.second->setColor(p.first.color);
            }
        }

        highlightedPolygon = std::nullopt;
        mapInterface->invalidate();
    }
}

bool PolygonLayer::onClickUnconfirmed(const ::Vec2F &posScreen) {
    const auto handler = callbackHandler;
    if (!handler) {
        return false;
    }
    if (highlightedPolygon) {
        if (handler->onClickConfirmed(*highlightedPolygon)) {
            selectedPolygon = highlightedPolygon;

            highlightedPolygon = std::nullopt;
            mapInterface->invalidate();
            return true;
        }
    }
    return false;
}

bool PolygonLayer::onClickConfirmed(const ::Vec2F &posScreen) {
    const auto handler = callbackHandler;
    if (!handler) {
        return false;
    }
    if (highlightedPolygon) {
        if (handler->onClickUnconfirmed(*highlightedPolygon)) {
            selectedPolygon = highlightedPolygon;

            highlightedPolygon = std::nullopt;
            mapInterface->invalidate();
            return true;
        }
    }
    return false;
}

void PolygonLayer::setMaskingObject(const std::shared_ptr<::MaskingObjectInterface> &maskingObject) {
    this->mask = maskingObject;
    generateRenderPasses();
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void PolygonLayer::setLayerClickable(bool isLayerClickable) {
    if (this->isLayerClickable == isLayerClickable)
        return;
    this->isLayerClickable = isLayerClickable;
    if (mapInterface) {
        if (isLayerClickable) {
            mapInterface->getTouchHandler()->addListener(shared_from_this());
        } else {
            mapInterface->getTouchHandler()->removeListener(shared_from_this());
        }
    }
}

void PolygonLayer::setRenderPassIndex(int32_t index) {
    renderPassIndex = index;
    generateRenderPasses();
}

void PolygonLayer::setBlendMode(::BlendMode blendMode) {
    this->blendMode = blendMode;
    std::lock_guard<std::recursive_mutex> lock(polygonsMutex);
    for (auto const &polygon : polygons) {
        for (auto &p : polygon.second) {
            p.second->getShaderProgram()->setBlendMode(blendMode);
        }
    }
}
