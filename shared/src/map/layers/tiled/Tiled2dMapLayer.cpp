/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapLayer.h"
#include "MapCamera3dInterface.h"
#include "MapCameraInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "LambdaTask.h"
#include "TaskConfig.h"
#include "ExecutionEnvironment.h"

Tiled2dMapLayer::Tiled2dMapLayer()
    : curT(0) {}

void Tiled2dMapLayer::setSourceInterfaces(const std::vector<WeakActor<Tiled2dMapSourceInterface>> &sourceInterfaces) {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    this->sourceInterfaces = sourceInterfaces;
    for (const auto &sourceInterface : sourceInterfaces) {
        if (isHidden) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::pause));
        }
        auto errorManager = this->errorManager;
        if (errorManager) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setErrorManager), errorManager);
        }
    }
}

void Tiled2dMapLayer::onAdded(const std::shared_ptr<::MapInterface> &mapInterface, int32_t layerIndex) {
    this->mapInterface = mapInterface;

    {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        for (const auto &sourceInterface: sourceInterfaces) {
            sourceInterface.syncAccess([](const auto &weakSource) {
                if (auto source = weakSource.lock()) source->setLayerAttached(true);
            });
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setMinZoomLevelIdentifier), minZoomLevelIdentifier);
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setMaxZoomLevelIdentifier), maxZoomLevelIdentifier);
        }
    }

    auto camera = std::dynamic_pointer_cast<MapCameraInterface>(mapInterface->getCamera());
    if (camera) {
        camera->addListener(shared_from_this());
        auto scheduler = mapInterface->getScheduler();
        if (scheduler) {
            // TODO: Replace ExecutionEnvironment::GRAPHICS with a dedicated UI thread execution environment
            scheduler->addTask(std::make_shared<LambdaTask>(
                TaskConfig("Tiled2dMapLayer_notifyListenerBoundsChange", 0, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                [camera]() {
                    camera->notifyListenerBoundsChange();
                }
            ));
        } else {
            camera->notifyListenerBoundsChange();
        }
    }
}

void Tiled2dMapLayer::onRemoved() {
    if (mapInterface) {
        auto camera = std::dynamic_pointer_cast<MapCameraInterface>(mapInterface->getCamera());
        if (camera) {
            camera->removeListener(shared_from_this());
        }
    }
    mapInterface = nullptr;
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        // Complete cancellation before the layer can release its source or the scheduler stops.
        sourceInterface.syncAccess([](const auto &weakSource) {
            if (auto source = weakSource.lock()) source->setLayerAttached(false);
        });
    }
}

void Tiled2dMapLayer::pause() {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::pause));
    }
}

void Tiled2dMapLayer::resume() {
    if (!isHidden) {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        for (const auto &sourceInterface : sourceInterfaces) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::resume));
        }
    }
}

void Tiled2dMapLayer::hide() {
    if (isHidden) {
        return;
    }
    isHidden = true;
    {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        for (const auto &sourceInterface: sourceInterfaces) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::pause));
        }
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapLayer::show() {
    if (isHidden == false) {
        return;
    }
    isHidden = false;
    {
        std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
        for (const auto &sourceInterface : sourceInterfaces) {
            sourceInterface.message(MFN(&Tiled2dMapSourceInterface::resume));
        }
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void Tiled2dMapLayer::onVisibleBoundsChanged(const ::RectCoord &visibleBounds, double zoom) {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapSourceInterface::onVisibleBoundsChanged),
                                visibleBounds, curT, zoom);
    }
}

void Tiled2dMapLayer::onCameraChange(const std::vector<float> &viewMatrix, const std::vector<float> &projectionMatrix, const ::Vec3D & origin, float verticalFov, float horizontalFov, float width, float height, float focusPointAltitude, const ::Coord & focusPointPosition, float zoom) {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    auto camera = mapInterface ? std::dynamic_pointer_cast<MapCameraInterface>(mapInterface->getCamera()) : nullptr;
    auto cameraPosition = camera ? camera->getLastCameraPosition() : std::nullopt;
    ::MapCamera3dMode cameraMode = ::MapCamera3dMode::ORBIT;
    if (camera) {
        auto camera3d = camera->asMapCamera3d();
        if (camera3d) {
            cameraMode = camera3d->getCameraMode();
        }
    }

    for (const auto &sourceInterface: sourceInterfaces) {
        sourceInterface.message(MailboxDuplicationStrategy::replaceNewest, MFN(&Tiled2dMapSourceInterface::onCameraChange),
                                viewMatrix, projectionMatrix, origin, verticalFov, horizontalFov, width, height, focusPointAltitude, focusPointPosition, zoom, cameraPosition, cameraMode);
    }
}

void Tiled2dMapLayer::onRotationChanged(float angle) {
    // not used
}

void Tiled2dMapLayer::onMapInteraction() {
    // not used
}

void Tiled2dMapLayer::setMaskingObject(const std::shared_ptr<::MaskingObjectInterface> &maskingObject) {}

void Tiled2dMapLayer::setMinZoomLevelIdentifier(std::optional<int32_t> value) {
    minZoomLevelIdentifier = value;
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setMinZoomLevelIdentifier), value);
    }
}

std::optional<int32_t> Tiled2dMapLayer::getMinZoomLevelIdentifier() {
    // TODO: adjust for multiple sources
    /* if (sourceInterface)
           return sourceInterface->getMinZoomLevelIdentifier();*/
    return std::nullopt;
}

void Tiled2dMapLayer::setMaxZoomLevelIdentifier(std::optional<int32_t> value) {
    maxZoomLevelIdentifier = value;
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setMaxZoomLevelIdentifier), value);
    }
}

std::optional<int32_t> Tiled2dMapLayer::getMaxZoomLevelIdentifier() {
    // TODO: adjust for multiple sources
    // if (sourceInterface)
    //        return sourceInterface->getMaxZoomLevelIdentifier();
    return std::nullopt;
}

LayerReadyState Tiled2dMapLayer::isReadyToRenderOffscreen() {
    bool isNotReady = false;
    for (const auto &source : sourceInterfaces) {
        auto state = source.syncAccess([](const auto &source) {
            if(auto strong = source.lock()) {
                return strong->isReadyToRenderOffscreen();
            }
            return LayerReadyState::ERROR;
        });
        switch (state) {
            case LayerReadyState::ERROR:
            case LayerReadyState::TIMEOUT_ERROR:
                return state;
            case LayerReadyState::NOT_READY:
                isNotReady = true;
                break;
            case LayerReadyState::READY:
                break;
        }
    }
    return isNotReady ? LayerReadyState::NOT_READY : LayerReadyState::READY;
}

void Tiled2dMapLayer::setErrorManager(const std::shared_ptr<::ErrorManager> &errorManager) {
    this->errorManager = errorManager;
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::setErrorManager), errorManager);
    }
}

void Tiled2dMapLayer::forceReload() {
    std::lock_guard<std::recursive_mutex> lock(sourcesMutex);
    for (const auto &sourceInterface : sourceInterfaces) {
        sourceInterface.message(MFN(&Tiled2dMapSourceInterface::forceReload));
    }
}

void Tiled2dMapLayer::setT(int t) {
    curT = t;

    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        auto camera = std::dynamic_pointer_cast<MapCameraInterface>(mapInterface->getCamera());
        if (camera) {
            onVisibleBoundsChanged(camera->getVisibleRect(), camera->getZoom());
        }
    }

    //onRasterTilesUpdated();
}
