#include "CameraDepthRange.h"
/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "MapCamera3d.h"
#include "MapCameraOrbitMath.h"
#include "Camera3dConfigFactory.h"
#include "Coord.h"
#include "CoordAnimation.h"
#include "CoordHelper.h"
#include "CoordinateSystemIdentifiers.h"
#include "DateHelper.h"
#include "DoubleAnimation.h"
#include "Logger.h"
#include "MapConfig.h"
#include "MapInterface.h"
#include "Matrix.h"
#include "MatrixD.h"
#include "Vec2D.h"
#include "Vec2DHelper.h"
#include "Vec2FHelper.h"
#include "Vec3DHelper.h"
#include "VectorHelper.h"

#include "Camera3dConfig.h"
#include "MapCamera3DHelper.h"
#include "Tiled2dMapElevationProvider.h"
#include <limits>
#include "TrackedCoordinate.h"

#include <algorithm>
#include <array>
#include <cmath>

#define ROTATION_THRESHOLD 20
#define ROTATION_LOCKING_ANGLE 10
#define ROTATION_LOCKING_FACTOR 1.5

#define GLOBE_MIN_ZOOM 200'000'000
#define GLOBE_MAX_ZOOM 5'000'000

MapCamera3d::MapCamera3d(const std::shared_ptr<MapInterface> &mapInterface, float screenDensityPpi)
    : mapInterface(mapInterface)
    , conversionHelper(mapInterface->getCoordinateConverterHelper())
    , mapCoordinateSystem(mapInterface->getMapConfig().mapCoordinateSystem)
    , screenDensityPpi(screenDensityPpi)
    , screenPixelAsRealMeterFactor(0.0254 / screenDensityPpi * mapCoordinateSystem.unitToScreenMeterFactor)
    , focusPointPosition(CoordinateSystemIdentifiers::EPSG4326(), 0, 0, 0)
    , cameraPitch(0)
    , zoomMin(GLOBE_MIN_ZOOM)
    , zoomMax(GLOBE_MAX_ZOOM)
    , lastOnTouchDownPoint(std::nullopt)
    , bounds(mapCoordinateSystem.bounds)
    , origin(0, 0, 0)
    , cameraZoomConfig(Camera3dConfigFactory::getBasicConfig()) {
    mapSystemRtl = mapCoordinateSystem.bounds.bottomRight.x > mapCoordinateSystem.bounds.topLeft.x;
    mapSystemTtb = mapCoordinateSystem.bounds.bottomRight.y > mapCoordinateSystem.bounds.topLeft.y;
    updateZoom(GLOBE_MIN_ZOOM);
}

void MapCamera3d::viewportSizeChanged() {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return;
    }

    Vec2I viewportSize = renderingContext->getViewportSize();
    if (viewportSize.x > 0 && viewportSize.y > 0 && zoomMin < 0) {
        double boundsWidthM = std::abs(bounds.topLeft.x - bounds.bottomRight.x);
        double boundsHeightM = std::abs(bounds.topLeft.y - bounds.bottomRight.y);
        double widthDeviceM = screenPixelAsRealMeterFactor * viewportSize.x;
        double heightDeviceM = screenPixelAsRealMeterFactor * viewportSize.y;
        zoomMin = std::max(boundsHeightM / heightDeviceM, boundsWidthM / widthDeviceM);
        updateZoom(zoom);
    }

    updateMatrices();

    notifyListeners(ListenerType::BOUNDS);
}

std::shared_ptr<MapCameraOrbitAccess> MapCameraOrbitAccess::fromCamera(const std::shared_ptr<MapCamera3dInterface> &camera) {
    // Cast in the defining module for Android shared-library RTTI.
    return camera ? std::dynamic_pointer_cast<MapCameraOrbitAccess>(camera) : nullptr;
}

std::optional<MapCameraOrbitState> MapCamera3d::captureOrbitState() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (cameraFrozen || cameraMode != MapCamera3dMode::ORBIT || customViewMatrixEnabled || customProjectionMatrixEnabled)
        return std::nullopt;
    return MapCameraOrbitState{focusPointPosition, angle, cameraPitch, zoom, cameraZoomConfig.key};
}

bool MapCamera3d::ownsOrbitState(const std::string &owner, const MapCameraOrbitState &expected) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    const auto actual = captureOrbitState();
    const auto [expectedFocus, expectedZoom] = getBoundsCorrectedCoords(expected.focus, clampedOrbitZoom(expected.zoom));
    return actual && cameraZoomConfig.key == owner &&
           actual->focus.systemIdentifier == expectedFocus.systemIdentifier &&
           std::abs(actual->focus.x - expectedFocus.x) < 1e-8 && std::abs(actual->focus.y - expectedFocus.y) < 1e-8 &&
           std::abs(actual->focus.z - expectedFocus.z) < .05 &&
           std::abs(std::remainder(actual->rotationDegrees - expected.rotationDegrees, 360)) < .001 &&
           std::abs(actual->pitchDegrees - clampedOrbitPitch(expected.pitchDegrees)) < .001 &&
           std::abs(actual->zoom - expectedZoom) < std::max(.01, actual->zoom * 1e-6);
}

bool MapCamera3d::constrainOrbitState(MapCameraOrbitState &state) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    const auto pitch = clampedOrbitPitch(state.pitchDegrees);
    const auto [focus, boundedZoom] = getBoundsCorrectedCoords(state.focus, clampedOrbitZoom(state.zoom));
    const bool changed = pitch != state.pitchDegrees || boundedZoom != state.zoom ||
                         focus.x != state.focus.x || focus.y != state.focus.y;
    state.focus = focus;
    state.pitchDegrees = pitch;
    state.zoom = boundedZoom;
    return changed;
}

void MapCamera3d::adjustOrbitState(MapCameraOrbitState &state, double rotationDelta, double pitchDelta, double zoomScale) {
    if (!std::isfinite(rotationDelta) || !std::isfinite(pitchDelta) || !std::isfinite(zoomScale) || zoomScale <= 0) return;
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (config.rotationEnabled)
        state.rotationDegrees = std::remainder(state.rotationDegrees + rotationDelta, 360);
    if (minPitchDegrees && maxPitchDegrees && *minPitchDegrees < *maxPitchDegrees)
        state.pitchDegrees += pitchDelta;
    state.zoom /= zoomScale;
    constrainOrbitState(state);
}

bool MapCamera3d::applyOrbitState(MapCameraOrbitState &state, const std::string &owner, const MapCameraOrbitState &expected,
                                  bool userInteraction) {
    if (state.focus.systemIdentifier != 4326 ||
        !std::isfinite(state.focus.x) || !std::isfinite(state.focus.y) || !std::isfinite(state.focus.z) ||
        !std::isfinite(state.rotationDegrees) || !std::isfinite(state.pitchDegrees) || !std::isfinite(state.zoom)) return false;
    {
        std::lock_guard<std::recursive_mutex> animationLock(animationMutex);
        std::lock_guard<std::recursive_mutex> parameterLock(paramMutex);
        if (!ownsOrbitState(expected.ownerKey, expected)) return false;
        if (coordAnimation) { coordAnimation->cancel(); coordAnimation = nullptr; }
        if (zoomAnimation) { zoomAnimation->cancel(); zoomAnimation = nullptr; }
        if (rotationAnimation) { rotationAnimation->cancel(); rotationAnimation = nullptr; }
        if (pitchAnimation) { pitchAnimation->cancel(); pitchAnimation = nullptr; }
        if (verticalDisplacementAnimation) { verticalDisplacementAnimation->cancel(); verticalDisplacementAnimation = nullptr; }
        constrainOrbitState(state);
        cameraZoomConfig.key = owner;
        cameraZoomConfig.allowUserInteraction = true;
        cameraZoomConfig.rotationSpeed.reset();
        cameraZoomConfig.pitchInterpolationValues = CameraInterpolation({CameraInterpolationValue(0, state.pitchDegrees)});
        cameraZoomConfig.verticalDisplacementInterpolationValues = CameraInterpolation({CameraInterpolationValue(0, 0)});
        focusPointPosition = state.focus;
        angle = std::fmod(state.rotationDegrees + 360.0, 360.0);
        inertia = std::nullopt;
        updateZoom(state.zoom);
        validVpMatrix = false;
        state = {focusPointPosition, angle, cameraPitch, zoom, cameraZoomConfig.key};
    }
    notifyListeners(static_cast<ListenerType>(ListenerType::BOUNDS | ListenerType::ROTATION |
        (userInteraction ? ListenerType::MAP_INTERACTION : 0)));
    mapInterface->invalidate();
    return true;
}

void MapCamera3d::restoreZoomLimitsPreservingView(double minZoom, double maxZoom) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    zoomMin = minZoom;
    zoomMax = maxZoom;
}

void MapCamera3d::freeze(bool freeze) {
    {
        std::lock_guard<std::recursive_mutex> animationLock(animationMutex);
        std::lock_guard<std::recursive_mutex> parameterLock(paramMutex);
        cameraFrozen = freeze;
        if (coordAnimation)
            coordAnimation->cancel();
        if (zoomAnimation)
            zoomAnimation->cancel();
        if (rotationAnimation)
            rotationAnimation->cancel();
        if (pitchAnimation)
            pitchAnimation->cancel();
        inertia = std::nullopt;
    }
}

void MapCamera3d::moveToCenterPositionZoom(const ::Coord &centerPosition, double zoom, bool animated) {
    if (cameraFrozen)
        return;
    inertia = std::nullopt;
    auto [focusPosition, focusZoom] =
        getBoundsCorrectedCoords(conversionHelper->convert(focusPointPosition.systemIdentifier, centerPosition), zoom);

    if (animated && bounds.topLeft.x == mapCoordinateSystem.bounds.topLeft.x &&
        bounds.bottomRight.x == mapCoordinateSystem.bounds.bottomRight.x) {
        // wrappable on longitude
        if (focusPosition.x - focusPointPosition.x > 180.0) {
            focusPosition.x -= 360.0;
        } else if (focusPosition.x - focusPointPosition.x < -180.0) {
            focusPosition.x += 360.0;
        }
    }

    if (animated) {
        std::weak_ptr<MapCamera3d> weakSelf = std::static_pointer_cast<MapCamera3d>(shared_from_this());
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        coordAnimation = std::make_shared<CoordAnimation>(
            cameraZoomConfig.animationDurationMs, focusPointPosition, focusPosition, centerPosition,
            InterpolatorFunction::EaseInOut,
            [weakSelf](Coord positionMapSystem) {
                if (auto selfPtr = weakSelf.lock()) {
                    assert(positionMapSystem.systemIdentifier == 4326);
                    std::lock_guard<std::recursive_mutex> lock(selfPtr->paramMutex);
                    selfPtr->focusPointPosition = positionMapSystem;
                    selfPtr->clampCenterToPaddingCorrectedBounds();
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                }
            },
            [weakSelf] {
                if (auto selfPtr = weakSelf.lock()) {
                    assert(selfPtr->coordAnimation->endValue.systemIdentifier == 4326);
                    std::lock_guard<std::recursive_mutex> lock(selfPtr->paramMutex);
                    selfPtr->focusPointPosition = selfPtr->coordAnimation->endValue;
                    selfPtr->clampCenterToPaddingCorrectedBounds();
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                    selfPtr->coordAnimation = nullptr;
                }
            });
        coordAnimation->start();
        setZoom(focusZoom, true);

        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }

    } else {
        assert(focusPosition.systemIdentifier == 4326);
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        this->focusPointPosition = focusPosition;
        updateZoom(focusZoom);
        validVpMatrix = false;
        notifyListeners(ListenerType::BOUNDS);

        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
    }
}

void MapCamera3d::moveToCenterPosition(const ::Coord &centerPosition, bool animated) {
    if (cameraFrozen)
        return;
    inertia = std::nullopt;
    auto [focusPosition, focusZoom] =
        getBoundsCorrectedCoords(conversionHelper->convert(focusPointPosition.systemIdentifier, centerPosition), zoom);

    if (animated && bounds.topLeft.x == mapCoordinateSystem.bounds.topLeft.x &&
        bounds.bottomRight.x == mapCoordinateSystem.bounds.bottomRight.x) {
        // wrappable on longitude
        if (focusPosition.x - focusPointPosition.x > 180.0) {
            focusPosition.x -= 360.0;
        } else if (focusPosition.x - focusPointPosition.x < -180.0) {
            focusPosition.x += 360.0;
        }
    }

    if (animated) {
        std::weak_ptr<MapCamera3d> weakSelf = std::static_pointer_cast<MapCamera3d>(shared_from_this());
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        coordAnimation = std::make_shared<CoordAnimation>(
            cameraZoomConfig.animationDurationMs, focusPointPosition, focusPosition, centerPosition,
            InterpolatorFunction::EaseInOut,
            [weakSelf](Coord positionMapSystem) {
                if (auto selfPtr = weakSelf.lock()) {
                    assert(positionMapSystem.systemIdentifier == 4326);
                    selfPtr->focusPointPosition = positionMapSystem;
                    selfPtr->clampCenterToPaddingCorrectedBounds();
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                }
            },
            [weakSelf] {
                if (auto selfPtr = weakSelf.lock()) {
                    assert(selfPtr->coordAnimation->endValue.systemIdentifier == 4326);
                    selfPtr->focusPointPosition = selfPtr->coordAnimation->endValue;
                    selfPtr->clampCenterToPaddingCorrectedBounds();
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                    selfPtr->coordAnimation = nullptr;
                }
            });
        coordAnimation->start();
        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
    } else {
        assert(focusPosition.systemIdentifier == 4326);
        this->focusPointPosition = focusPosition;
        validVpMatrix = false;
        notifyListeners(ListenerType::BOUNDS);
        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
    }
}

void MapCamera3d::moveToBoundingBox(const RectCoord &boundingBox, float paddingPc, bool animated, std::optional<double> minZoom,
                                    std::optional<double> maxZoom) {
    if (cameraFrozen) {
        return;
    }

    assert(boundingBox.topLeft.systemIdentifier == 4326);

    Vec2I sizeViewport = mapInterface->getRenderingContext()->getViewportSize();

    auto distance =
        calculateDistance(boundingBox.topLeft.y, boundingBox.topLeft.x, boundingBox.bottomRight.y, boundingBox.bottomRight.x);
    auto pFactor = 1.0 + 2.0 * paddingPc;
    distance = Vec2F(distance.x * pFactor, distance.y * pFactor);
    auto zoom = zoomForMeterWidth(sizeViewport, distance);

    // the user of moveToBoundingBox wants that the bounding box is centered,
    // if you have camera verticaldisplacement, this is not the case, this should
    // be fixed for this function as it only works with 0
    assert(valueForZoom(cameraZoomConfig.verticalDisplacementInterpolationValues, zoom) == 0);

    auto x = 0.5 * boundingBox.topLeft.x + 0.5 * boundingBox.bottomRight.x;
    auto y = 0.5 * boundingBox.topLeft.y + 0.5 * boundingBox.bottomRight.y;
    auto z = 0.5 * boundingBox.topLeft.z + 0.5 * boundingBox.bottomRight.z;

    auto center = Coord(boundingBox.topLeft.systemIdentifier, x, y, z);
    moveToCenterPositionZoom(center, zoom, animated);
}

::Coord MapCamera3d::getCenterPosition() {
    if (cameraMode == ::MapCamera3dMode::POSE) {
        auto mapInterface = this->mapInterface;
        auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
        if (!renderingContext) {
            return poseCameraState.position;
        }

        auto sizeViewport = renderingContext->getViewportSize();
        {
            std::lock_guard<std::recursive_mutex> lock(matrixMutex);
            if (!validVpMatrix) {
                updateMatrices();
            }
        }
        return getPoseCenterPosition(sizeViewport);
    }

    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    assert(focusPointPosition.systemIdentifier == 4326);
    return focusPointPosition;
}

void MapCamera3d::setZoom(double zoom, bool animated) {
    if (cameraFrozen) {
        return;
    }

    if (cameraMode == ::MapCamera3dMode::POSE) {
        auto mapInterface = this->mapInterface;
        auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
        auto sizeViewport = renderingContext ? renderingContext->getViewportSize() : Vec2I(0, 0);
        const double targetZoom = std::clamp(zoom, zoomMax, zoomMin);
        const double distanceMeters = std::max(1.0, Vec3DHelper::length(cartesianFromCoord(getCenterPosition()) - cartesianFromCoord(poseCameraState.position)) * 6378137.0);
        const double pixelsPerMeter = this->screenDensityPpi / 0.0254;
        const double width = std::max(1, sizeViewport.x);
        const double halfViewportMeters = targetZoom * width / pixelsPerMeter / 2.0;
        const double horizontalFovRadians = 2.0 * std::atan2(halfViewportMeters, distanceMeters);
        const double aspect = std::max(0.1, sizeViewport.y > 0 ? double(sizeViewport.x) / double(sizeViewport.y) : 1.0);
        const double verticalFovDegrees = std::clamp(horizontalFovRadians * 180.0 / M_PI / aspect, 1.0, 140.0);

        {
            std::lock_guard<std::recursive_mutex> lock(paramMutex);
            poseCameraState.verticalFovDegrees = verticalFovDegrees;
            validVpMatrix = false;
        }

        notifyListeners(ListenerType::BOUNDS);
        if (mapInterface) {
            mapInterface->invalidate();
        }
        return;
    }

    double targetZoom = std::clamp(zoom, zoomMax, zoomMin);

    if (animated) {
        std::weak_ptr<MapCamera3d> weakSelf = std::static_pointer_cast<MapCamera3d>(shared_from_this());
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        zoomAnimation = std::make_shared<DoubleAnimation>(
            cameraZoomConfig.animationDurationMs, this->zoom, targetZoom, InterpolatorFunction::EaseIn,
            [weakSelf](double zoom) {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->setZoom(zoom, false);
                }
            },
            [weakSelf, targetZoom] {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->setZoom(targetZoom, false);
                    selfPtr->zoomAnimation = nullptr;
                }
            });
        zoomAnimation->start();
        mapInterface->invalidate();
    } else {
        updateZoom(zoom);
        validVpMatrix = false;
        notifyListeners(ListenerType::BOUNDS);
        mapInterface->invalidate();
    }
}

double MapCamera3d::getZoom() {
    if (cameraMode == ::MapCamera3dMode::POSE) {
        auto mapInterface = this->mapInterface;
        auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
        return getPoseDerivedZoom(renderingContext ? renderingContext->getViewportSize() : Vec2I(0, 0));
    }
    return zoom;
}

void MapCamera3d::setRotation(float angle, bool animated) {
    if (cameraFrozen)
        return;
    if (cameraMode == ::MapCamera3dMode::POSE) {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        poseCameraState.yawDegrees = angle;
        validVpMatrix = false;
        notifyListeners(ListenerType::ROTATION | ListenerType::BOUNDS);
        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
        return;
    }
    double newAngle = (angle > 360 || angle < 0) ? fmod(angle + 360.0, 360.0) : angle;
    if (animated) {
        double currentAngle = fmod(this->angle, 360.0);
        if (std::abs(currentAngle - newAngle) > std::abs(currentAngle - (newAngle + 360.0))) {
            newAngle += 360.0;
        } else if (std::abs(currentAngle - newAngle) > std::abs(currentAngle - (newAngle - 360.0))) {
            newAngle -= 360.0;
        }
        std::weak_ptr<MapCamera3d> weakSelf = std::static_pointer_cast<MapCamera3d>(shared_from_this());
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        rotationAnimation = std::make_shared<DoubleAnimation>(
            cameraZoomConfig.animationDurationMs, currentAngle, newAngle, InterpolatorFunction::Linear,
            [weakSelf](double angle) {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->setRotation(angle, false);
                }
            },
            [weakSelf, newAngle] {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->setRotation(newAngle, false);
                    selfPtr->rotationAnimation = nullptr;
                }
            });
        rotationAnimation->start();
        auto mapInterface = this->mapInterface;
    } else {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        double angleDiff = newAngle - this->angle;
        Coord centerScreen = focusPointPosition;
        Coord realCenter = getCenterPosition();
        Vec2D rotatedDiff =
            Vec2DHelper::rotate(Vec2D(centerScreen.x - realCenter.x, centerScreen.y - realCenter.y), Vec2D(0.0, 0.0), angleDiff);
        focusPointPosition.x = realCenter.x + rotatedDiff.x;
        focusPointPosition.y = realCenter.y + rotatedDiff.y;

        this->angle = newAngle;
        validVpMatrix = false;
        notifyListeners(ListenerType::ROTATION | ListenerType::BOUNDS);
        if (mapInterface) {
            mapInterface->invalidate();
        }
    }
}

float MapCamera3d::getRotation() { return cameraMode == ::MapCamera3dMode::POSE ? poseCameraState.yawDegrees : angle; }

void MapCamera3d::setPaddingLeft(float padding) {
    paddingLeft = padding;
    std::lock_guard<std::recursive_mutex> lock(animationMutex);
    if (coordAnimation && coordAnimation->helperCoord.has_value()) {
        double targetZoom = (zoomAnimation) ? zoomAnimation->endValue : getZoom();
        const auto [adjPosition, adjZoom] =
            getBoundsCorrectedCoords(adjustCoordForPadding(*coordAnimation->helperCoord, targetZoom), targetZoom);
        coordAnimation->endValue = adjPosition;
        if (zoomAnimation) {
            zoomAnimation->endValue = adjZoom;
        }
    } else {
        clampCenterToPaddingCorrectedBounds();
    }
}

void MapCamera3d::setPaddingRight(float padding) {
    paddingRight = padding;
    std::lock_guard<std::recursive_mutex> lock(animationMutex);
    if (coordAnimation && coordAnimation->helperCoord.has_value()) {
        double targetZoom = (zoomAnimation) ? zoomAnimation->endValue : getZoom();
        const auto [adjPosition, adjZoom] =
            getBoundsCorrectedCoords(adjustCoordForPadding(*coordAnimation->helperCoord, targetZoom), targetZoom);
        coordAnimation->endValue = adjPosition;
        if (zoomAnimation) {
            zoomAnimation->endValue = adjZoom;
        }
    } else {
        clampCenterToPaddingCorrectedBounds();
    }
}

void MapCamera3d::setPaddingTop(float padding) {
    paddingTop = padding;
    std::lock_guard<std::recursive_mutex> lock(animationMutex);
    if (coordAnimation && coordAnimation->helperCoord.has_value()) {
        double targetZoom = (zoomAnimation) ? zoomAnimation->endValue : getZoom();
        const auto [adjPosition, adjZoom] =
            getBoundsCorrectedCoords(adjustCoordForPadding(*coordAnimation->helperCoord, targetZoom), targetZoom);
        coordAnimation->endValue = adjPosition;
        if (zoomAnimation) {
            zoomAnimation->endValue = adjZoom;
        }
    } else {
        clampCenterToPaddingCorrectedBounds();
    }
}

void MapCamera3d::setPaddingBottom(float padding) {
    paddingBottom = padding;
    std::lock_guard<std::recursive_mutex> lock(animationMutex);
    if (coordAnimation && coordAnimation->helperCoord.has_value()) {
        double targetZoom = (zoomAnimation) ? zoomAnimation->endValue : getZoom();
        const auto [adjPosition, adjZoom] =
            getBoundsCorrectedCoords(adjustCoordForPadding(*coordAnimation->helperCoord, targetZoom), targetZoom);
        coordAnimation->endValue = adjPosition;
        if (zoomAnimation) {
            zoomAnimation->endValue = adjZoom;
        }
    } else {
        clampCenterToPaddingCorrectedBounds();
    }
}

void MapCamera3d::addListener(const std::shared_ptr<MapCameraListenerInterface> &listener) {
    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    if (listeners.count(listener) == 0) {
        listeners.insert(listener);
    }
}

void MapCamera3d::removeListener(const std::shared_ptr<MapCameraListenerInterface> &listener) {
    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    if (listeners.count(listener) > 0) {
        listeners.erase(listener);
    }
}

std::shared_ptr<::CameraInterface> MapCamera3d::asCameraInterface() { return shared_from_this(); }

std::shared_ptr<TrackedCoordinateInterface> MapCamera3d::createTrackedCoordinate(
    const ::Coord &coordinate,
    const std::shared_ptr<TrackedCoordinateCallbackInterface> &callback) {
    std::weak_ptr<MapCamera3d> weakSelf = shared_from_this();
    auto trackedCoordinate = std::make_shared<TrackedCoordinate>(
        coordinate,
        callback,
        [weakSelf](const Coord &trackedCoordinate, bool visible) -> std::optional<Vec2F> {
            auto self = weakSelf.lock();
            if (!self || !visible || !self->coordIsVisibleOnScreen(trackedCoordinate, 0.0f)) {
                return std::nullopt;
            }
            return self->screenPosFromCoord(trackedCoordinate);
        });

    {
        std::lock_guard<std::recursive_mutex> lock(trackedCoordinateMutex);
        trackedCoordinates.emplace_back(trackedCoordinate);
    }

    trackedCoordinate->notifyScreenPositionChanged();
    return trackedCoordinate;
}

std::vector<float> MapCamera3d::getVpMatrix() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return VectorHelper::clone(vpMatrix);
}

std::optional<MapCamera3d::RenderState> MapCamera3d::getRenderState() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    if (!validVpMatrix || viewMatrix.size() != 16 || projectionMatrix.size() != 16 ||
        vpMatrix.size() != 16 || !lastCameraPosition) {
        return std::nullopt;
    }
    return RenderState{viewMatrix, projectionMatrix, vpMatrix, origin, *lastCameraPosition, lastScalingFactor,
                       lastViewportSize};
}

void MapCamera3d::updateMatrices() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    computeMatrices(focusPointPosition, false);
}

std::optional<std::tuple<std::vector<double>, std::vector<double>, Vec3D>> MapCamera3d::computeMatrices(const Coord &focusCoord,
                                                                                                        bool onlyReturnResult,
                                                                                                        bool storeClearanceZoom) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);

    std::vector<double> newViewMatrix(16, 0.0);
    std::vector<double> newProjectionMatrix(16, 0.0);

    const float R = 6378137.0;

    Vec2I sizeViewport = mapInterface->getRenderingContext()->getViewportSize();

    double fovy = 0.0;
    double fovx = 0.0;
    double vpr = sizeViewport.y != 0 ? (double)sizeViewport.x / (double)sizeViewport.y : 1.0;
    const Vec3D focusSurface = cartesianFromCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), focusCoord.x, focusCoord.y, 0.0));
    Vec3D newOrigin = Vec3DHelper::normalize(focusSurface);

    if (cameraMode == ::MapCamera3dMode::POSE) {
        if (clampPoseAltitudeToTerrain()) {
            // Elevation data may only arrive after the pose was set; defer the listener
            // notification to update(), as notifyListeners re-enters the matrix update.
            eyeStateNotifyPending = true;
        }
        const auto posePosition = poseCameraState.position;
        const auto cameraWorld = cartesianFromCoord(posePosition);
        newOrigin = Vec3DHelper::normalize(cartesianFromCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), posePosition.x, posePosition.y, 0.0)));

        Vec3D east(1.0, 0.0, 0.0);
        Vec3D north(0.0, 1.0, 0.0);
        Vec3D up(0.0, 0.0, 1.0);
        getPoseBasis(posePosition, east, north, up);

        Vec3D forward = north;
        Vec3D right = east;

        forward = Vec3DHelper::normalize(rotateVectorAroundAxis(forward, up, poseCameraState.yawDegrees));
        right = Vec3DHelper::normalize(rotateVectorAroundAxis(right, up, poseCameraState.yawDegrees));

        forward = Vec3DHelper::normalize(rotateVectorAroundAxis(forward, right, poseCameraState.pitchDegrees));
        up = Vec3DHelper::normalize(rotateVectorAroundAxis(up, right, poseCameraState.pitchDegrees));

        right = Vec3DHelper::normalize(rotateVectorAroundAxis(right, forward, poseCameraState.rollDegrees));
        up = Vec3DHelper::normalize(rotateVectorAroundAxis(up, forward, poseCameraState.rollDegrees));

        const auto eye = cameraWorld - newOrigin;
        const auto center = eye + forward;

        fovy = poseCameraState.verticalFovDegrees;
        fovx = fovy * vpr;
        // Only optics here; depth is computed from the final world-space eye below.
        MatrixD::perspectiveM(newProjectionMatrix, 0, fovy, vpr, 1.0, 2.0);
        if (customProjectionMatrixEnabled && customProjectionMatrix.size() == 16) {
            newProjectionMatrix = customProjectionMatrix;
        }
        MatrixD::setLookAtM(newViewMatrix, 0, eye.x, eye.y, eye.z, center.x, center.y, center.z, up.x, up.y, up.z);
    } else {
        const double longitude = focusCoord.x;
        const double latitude = focusCoord.y;
        const double focusPointAltitude = std::max(focusCoord.z, orbitFocusLiftMeters().value_or(focusCoord.z));
        double cameraDistance = getCameraDistance(sizeViewport, zoom);
        fovx = getCameraFieldOfView();
        const double minCameraDistance = 1.05;
        if (!orbitVerticalFieldOfView && depthRenderingOwners.empty() && cameraDistance < minCameraDistance) {
            double d = minCameraDistance * R;
            double pixelsPerMeter = this->screenDensityPpi / 0.0254;
            double w = (double)sizeViewport.x;
            fovx = atan2(zoom * w / pixelsPerMeter / 2.0, d) * 2.0 / M_PI * 180.0;
            cameraDistance = minCameraDistance;
        }

        fovy = orbitVerticalFieldOfView ? *orbitVerticalFieldOfView : fovx / vpr;

        std::vector<double> basicProjectionMatrix(16, 0.0);
        MatrixD::perspectiveM(basicProjectionMatrix, 0, fovy, vpr, 1.0, 2.0);

        double paddingTopRel = paddingTop / sizeViewport.y;
        double paddingBottomRel = paddingBottom / sizeViewport.y;
        double paddingLeftRel = paddingLeft / sizeViewport.x;
        double paddingRightRel = paddingRight / sizeViewport.x;

        double scaleX = (2.0 - paddingLeftRel - paddingTopRel) / 2.0;
        double scaleY = (2.0 - paddingBottomRel - paddingRightRel) / 2.0;
        double scale = std::min(scaleX, scaleY);

        double offsetX = (paddingLeftRel - paddingRightRel);
        double offsetY = (paddingBottomRel - paddingTopRel);

        std::vector<double> paddingMatrix = {scale, 0,     0, 0,
                                             0,     scale, 0, 0,
                                             0,     0,     1, 0, offsetX, offsetY - cameraVerticalDisplacement, 0, 1};

        MatrixD::multiplyMM(newProjectionMatrix, 0, paddingMatrix, 0, basicProjectionMatrix, 0);

        const double lo = (longitude - 180.0) * M_PI / 180.0;
        const double la = (latitude - 90.0) * M_PI / 180.0;
        const double x = (1.0 * sin(la) * cos(lo));
        const double y = (1.0 * cos(la));
        const double z = -(1.0 * sin(la) * sin(lo));

        newOrigin = Vec3D(x, y, z);

        if (customProjectionMatrixEnabled && customProjectionMatrix.size() == 16) {
            newProjectionMatrix = customProjectionMatrix;
        }

        const auto buildViewMatrix = [&](double distance) {
            MatrixD::setIdentityM(newViewMatrix, 0);

            MatrixD::translateM(newViewMatrix, 0, 0.0, 0, -distance);
            MatrixD::rotateM(newViewMatrix, 0, -cameraPitch, 1.0, 0.0, 0.0);
            MatrixD::rotateM(newViewMatrix, 0, -angle, 0.0, 0.0, 1.0);

            MatrixD::translateM(newViewMatrix, 0, 0, 0, -1 - focusPointAltitude / R);

            MatrixD::rotateM(newViewMatrix, 0.0, latitude, 1.0, 0.0, 0.0);
            MatrixD::rotateM(newViewMatrix, 0.0, -longitude, 0.0, 1.0, 0.0);
            MatrixD::rotateM(newViewMatrix, 0.0, -90.0, 0.0, 1.0, 0.0);
            MatrixD::translateM(newViewMatrix, 0, x, y, z);
        };

        // How far (metres) the eye at the given distance lies below terrain + clearance;
        // <= 0 when it is clear or there is nothing to check (high eye, missing terrain data).
        const auto clearanceDeficitMeters = [&](double distance) {
            buildViewMatrix(distance);
            std::vector<double> checkInverseView(16, 0.0);
            if (!MatrixD::invertM(checkInverseView, 0, newViewMatrix, 0)) {
                return 0.0;
            }
            Vec4D eyeRelative4 = MatrixD::multiply(checkInverseView, Vec4D(0.0, 0.0, 0.0, 1.0));
            Vec3D eyeRelative(eyeRelative4.x / eyeRelative4.w, eyeRelative4.y / eyeRelative4.w, eyeRelative4.z / eyeRelative4.w);
            const Coord eyeGeographic = geographicFromCartesian(eyeRelative + newOrigin);
            if (eyeGeographic.z >= terrainActivationAltitudeMeters) {
                return 0.0;
            }
            const auto terrainElevation = terrainElevationMeters(eyeGeographic);
            if (!terrainElevation) {
                return 0.0;
            }
            return (*terrainElevation + minimumClearanceMeters) - eyeGeographic.z;
        };

        if (customViewMatrixEnabled && customViewMatrix.size() == 16) {
            newViewMatrix = customViewMatrix;
        } else if (terrainElevationProviders.empty()) {
            buildViewMatrix(cameraDistance);
        } else {
            // Keep the eye above terrain + clearance by pushing it back along the view ray.
            // The focus sits on the (smoothed) terrain under it, but a pitched view can still put
            // higher terrain under the eye. The pushed-back eye must not depend on the requested
            // distance: otherwise zooming in further moves the eye up and down and the map
            // appears to zoom out again.
            // Bracket the clearance crossing on the ray, then bisect it, so every distance
            // below the crossing resolves to the same eye.
            const double initialDeficit = clearanceDeficitMeters(cameraDistance);
            if (initialDeficit > 0.0) {
                constexpr double minimumVerticalRate = 0.02;
                const double verticalRate = std::max(minimumVerticalRate, std::cos(cameraPitch * M_PI / 180.0));
                double clearDistance = cameraDistance;
                double blockedDistance = cameraDistance;
                double step = (initialDeficit / verticalRate) / R;
                bool bracketed = false;
                for (int expansion = 0; expansion < 8; ++expansion) {
                    clearDistance = blockedDistance + step;
                    if (clearanceDeficitMeters(clearDistance) <= 0.0) {
                        bracketed = true;
                        break;
                    }
                    blockedDistance = clearDistance;
                    step *= 2.0;
                }
                if (bracketed) {
                    constexpr double toleranceMeters = 0.05;
                    for (int iteration = 0; iteration < 24 && (clearDistance - blockedDistance) * R > toleranceMeters; ++iteration) {
                        const double middle = 0.5 * (blockedDistance + clearDistance);
                        if (clearanceDeficitMeters(middle) > 0.0) {
                            blockedDistance = middle;
                        } else {
                            clearDistance = middle;
                        }
                    }
                }
                cameraDistance = clearDistance;
                // Store the reachable zoom so style zoom, tile levels and gestures match the rendered eye.
                // Only update() stores it: it refreshes the focus lift first, other callers may see a stale lift.
                if (storeClearanceZoom && bracketed) {
                    updateZoom(MapCameraOrbitMath::zoomForDistance(clearDistance * R, sizeViewport.x, screenDensityPpi,
                                                                   getCameraFieldOfView()));
                }
            }
            buildViewMatrix(cameraDistance);
        }
    }

    std::vector<double> depthInverseView(16, 0.0);
    gluInvertMatrix(newViewMatrix, depthInverseView);
    const Vec4D depthEye = MatrixD::multiply(depthInverseView, Vec4D(0.0, 0.0, 0.0, 1.0));
    const Vec3D cameraWorld = Vec3D(depthEye.x / depthEye.w, depthEye.y / depthEye.w, depthEye.z / depthEye.w) + newOrigin;
    const Vec3D forward = Vec3DHelper::normalize(Vec3D(-depthInverseView[8], -depthInverseView[9], -depthInverseView[10]));
    double minimumTerrain = CameraDepthRange::minimumTerrainMeters;
    double maximumTerrain = CameraDepthRange::maximumTerrainMeters;
    for (const auto &provider : terrainElevationProviders) {
        if (!provider || !std::isfinite(provider->exaggeration)) {
            continue;
        }
        const double exaggeratedMinimum = provider->exaggeration * CameraDepthRange::minimumTerrainMeters;
        const double exaggeratedMaximum = provider->exaggeration * CameraDepthRange::maximumTerrainMeters;
        minimumTerrain = std::min({minimumTerrain, exaggeratedMinimum, exaggeratedMaximum});
        maximumTerrain = std::max({maximumTerrain, exaggeratedMinimum, exaggeratedMaximum});
    }
    const auto depthRange =
        CameraDepthRange::forCamera(cameraWorld, forward, newProjectionMatrix, minimumTerrain, maximumTerrain);
#ifdef __APPLE__
    const bool logarithmicDepthEnabled = depthRange.applyToProjection(newProjectionMatrix, true);
#else
    const bool logarithmicDepthEnabled = depthRange.applyToProjection(newProjectionMatrix, false);
#endif

    std::vector<double> newVpMatrix(16, 0.0);
    MatrixD::multiplyMM(newVpMatrix, 0, newProjectionMatrix, 0, newViewMatrix, 0);

    std::vector<double> newInverseMatrix(16, 0.0);
    gluInvertMatrix(newVpMatrix, newInverseMatrix);

    std::vector<float> newVpMatrixF = VectorHelper::convertToFloat(newVpMatrix);

    if (onlyReturnResult) {
        return std::tuple{newVpMatrix, newInverseMatrix, newOrigin};
    }

    std::vector<float> newProjectionMatrixF = VectorHelper::convertToFloat(newProjectionMatrix);
    std::vector<float> newViewMatrixF = VectorHelper::convertToFloat(newViewMatrix);

    std::vector<double> newInverseViewMatrix(16, 0.0);
    gluInvertMatrix(newViewMatrix, newInverseViewMatrix);
    Vec4D cameraOriginVector = MatrixD::multiply(newInverseViewMatrix, Vec4D(0.0, 0.0, 0.0, 1.0));
    Vec3D newCameraPosition = Vec3D(cameraOriginVector.x / cameraOriginVector.w, cameraOriginVector.y / cameraOriginVector.w,
            cameraOriginVector.z / cameraOriginVector.w);

    // Terrain data, the clearance and depth-policy changes move the eye or change the terrain
    // under it without any camera input. The listeners (tile selection) last saw the published
    // values; whenever the fresh ones drift from them, they learn about it on the next update,
    // like the pose clamp. Nothing is pending before the first publication.
    std::optional<double> newEyeTerrainMeters;
    if ((cameraMode == ::MapCamera3dMode::ORBIT || cameraMode == ::MapCamera3dMode::POSE) && !terrainElevationProviders.empty()) {
        newEyeTerrainMeters = terrainElevationMeters(geographicFromCartesian(newCameraPosition + newOrigin));
    }

    std::lock_guard<std::recursive_mutex> writeLock(matrixMutex);
    if (publishedCameraPosition) {
        const bool eyeMoved = Vec3DHelper::distance(*publishedCameraPosition, newCameraPosition) > 1e-7;
        const bool terrainChanged = publishedEyeTerrainMeters.has_value() != newEyeTerrainMeters.has_value() ||
                                    (newEyeTerrainMeters && std::abs(*publishedEyeTerrainMeters - *newEyeTerrainMeters) > 1e-3);
        if (eyeMoved || terrainChanged) {
            eyeStateNotifyPending = true;
        }
    }
    lastVpRotation = angle;
    lastVpZoom = zoom;
    vpMatrix = newVpMatrixF;
    vpMatrixD = newVpMatrix;
    inverseVPMatrix = newInverseMatrix;
    viewMatrix = newViewMatrixF;
    projectionMatrix = newProjectionMatrixF;
    verticalFov = fovy;
    horizontalFov = fovx;
    validVpMatrix = true;
    origin = newOrigin;
    lastScalingFactor = mapUnitsFromPixels(1.0);
    lastViewportSize = sizeViewport;
    lastCameraPosition = newCameraPosition;
    logarithmicDepthSettings = logarithmicDepthEnabled
        ? depthRange.logarithmicDepthSettings()
        : LogarithmicDepthSettings(false, 1.0, 2.0);
    return std::nullopt;
}

Vec3D MapCamera3d::getOrigin() {
    std::lock_guard<std::recursive_mutex> writeLock(matrixMutex);
    return origin;
}

LogarithmicDepthSettings MapCamera3d::getLogarithmicDepthSettings() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return logarithmicDepthSettings;
}

// Funktion zur Berechnung der Koeffizienten der projizierten Ellipse
void MapCamera3d::computeEllipseCoefficients(std::vector<double> &coefficients) {
    std::vector<double> tmp = VectorHelper::clone(vpMatrixD);
    MatrixD::translateM(tmp, 0, -origin.x, -origin.y, -origin.z);
    gluInvertMatrix(tmp, coefficients);
}

bool MapCamera3d::computeSphereEffectCoefficients(std::vector<float> &coefficients) {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    if (!validVpMatrix || !lastCameraPosition) {
        return false;
    }

    // Unproject in the local camera frame. Subtracting the world-space eye after
    // converting an inverse VP to floats loses the ray at close orbit distances.
    const auto &eye = *lastCameraPosition;
    const std::array<double, 3> eyeLocal{eye.x, eye.y, eye.z};
    const std::array<double, 3> eyeWorld{eye.x + origin.x, eye.y + origin.y, eye.z + origin.z};
    std::array<double, 9> rays;
    for (size_t column = 0; column < 3; ++column) {
        const size_t source = (column == 2 ? 3 : column) * 4;
        for (size_t row = 0; row < 3; ++row) {
            rays[column * 3 + row] = inverseVPMatrix[source + row] - eyeLocal[row] * inverseVPMatrix[source + 3];
        }
    }
    // One common scale preserves the off-axis projection and bounds the float inputs.
    const double scale = std::hypot(rays[6], rays[7], rays[8]);
    if (!std::isfinite(scale) || scale == 0.0) {
        return false;
    }
    coefficients.assign(16, 0.0f);
    for (size_t column = 0; column < 3; ++column) {
        for (size_t row = 0; row < 3; ++row) {
            coefficients[column * 4 + row] = static_cast<float>(rays[column * 3 + row] / scale);
        }
    }
    for (size_t row = 0; row < 3; ++row) {
        coefficients[12 + row] = static_cast<float>(eyeWorld[row]);
    }
    return true;
}

std::optional<std::vector<double>> MapCamera3d::getLastVpMatrixD() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return VectorHelper::clone(vpMatrixD);
}

std::optional<std::vector<float>> MapCamera3d::getLastVpMatrix() {
    // TODO: Add back as soon as visiblerect calculation is done
    //    if (!lastVpBounds) {
    //        return std::nullopt;
    //    }
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    std::vector<float> vpCopy;
    std::copy(vpMatrix.begin(), vpMatrix.end(), std::back_inserter(vpCopy));
    return vpCopy;
}

std::optional<std::vector<float>> MapCamera3d::getLastInverseVpMatrix() {
    // TODO: Add back as soon as visiblerect calculation is done
    //    if (!lastInverseVpBounds) {
    //        return std::nullopt;
    //    }
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    std::vector<float> inverseVpCopy(inverseVPMatrix.size());
    for (size_t i = 0; i < inverseVPMatrix.size(); ++i) {
        inverseVpCopy[i] = static_cast<float>(inverseVPMatrix[i]);
    }
    return inverseVpCopy;
}

std::optional<::RectCoord> MapCamera3d::getLastVpMatrixViewBounds() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return lastVpBounds;
}

std::optional<float> MapCamera3d::getLastVpMatrixRotation() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return lastVpRotation;
}

std::optional<float> MapCamera3d::getLastVpMatrixZoom() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return lastVpZoom;
}

std::optional<::Vec3D> MapCamera3d::getLastCameraPosition() {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return lastCameraPosition;
}

/** this method is called just before the update methods on all layers */
void MapCamera3d::update() {
    inertiaStep();
    if (cameraMode == ::MapCamera3dMode::POSE || cameraMode == ::MapCamera3dMode::ORBIT) {
        // Pose and orbit tile selections size terrain tiles from the slopes of the loaded DEM tiles,
        // so newly loaded DEM tiles must reach them without camera input.
        bool hasTerrain = false;
        {
            std::lock_guard<std::recursive_mutex> lock(paramMutex);
            hasTerrain = !terrainElevationProviders.empty();
        }
        const auto now = DateHelper::currentTimeMicros();
        if (hasTerrain) {
            const auto revision = terrainElevationRevision();
            if (revision != notifiedPoseTerrainRevision) {
                if (now - poseTerrainNotifyMicros >= 250000) {
                    notifiedPoseTerrainRevision = revision;
                    poseTerrainNotifyMicros = now;
                    eyeStateNotifyPending = true;
                } else if (auto map = this->mapInterface) {
                    // Throttled: an idle map draws no further frame, so request one to pick the change up.
                    map->invalidate();
                }
            }
        }
    }
    if (eyeStateNotifyPending.exchange(false)) {
        notifyListeners(ListenerType::BOUNDS);
    }
    if (cameraMode == ::MapCamera3dMode::ORBIT && cameraZoomConfig.rotationSpeed) {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        double speed = *(cameraZoomConfig.rotationSpeed);
        focusPointPosition.x = fmod(DateHelper::currentTimeMicros() * speed * 0.000003 + 180.0, 360.0) - 180.0;
        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
        notifyListeners(ListenerType::BOUNDS);
    }
    {
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        if (zoomAnimation) {
            std::static_pointer_cast<AnimationInterface>(zoomAnimation)->update();
        }
        if (rotationAnimation) {
            std::static_pointer_cast<AnimationInterface>(rotationAnimation)->update();
        }
        if (coordAnimation) {
            std::static_pointer_cast<AnimationInterface>(coordAnimation)->update();
        }
        if (pitchAnimation) {
            std::static_pointer_cast<AnimationInterface>(pitchAnimation)->update();
        }
        if (verticalDisplacementAnimation) {
            std::static_pointer_cast<AnimationInterface>(verticalDisplacementAnimation)->update();
        }
    }
    updateOrbitFocusTerrain();
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        computeMatrices(focusPointPosition, false, true);
    }
    if (depthRenderingNotifyPending.exchange(false)) {
        // Publish the new eye/FOV to tile selectors after the normal matrix update.
        // Defer callbacks so attaching or updating a layer cannot reenter its setup.
        notifyListeners(ListenerType::BOUNDS);
    }
}

std::vector<float> MapCamera3d::getInvariantModelMatrix(const ::Coord &coordinate, bool scaleInvariant, bool rotationInvariant) {
    Coord renderCoord = conversionHelper->convertToRenderSystem(coordinate);
    std::vector<float> newMatrix(16, 0);

    Matrix::setIdentityM(newMatrix, 0);
    Matrix::translateM(newMatrix, 0, renderCoord.x, renderCoord.y, renderCoord.z);

    if (scaleInvariant) {
        double zoomFactor = getScalingFactor();
        Matrix::scaleM(newMatrix, 0.0, zoomFactor, zoomFactor, 1.0);
    }

    if (rotationInvariant) {
        Matrix::rotateM(newMatrix, 0.0, -angle, 0.0, 0.0, 1.0);
    }

    Matrix::translateM(newMatrix, 0, -renderCoord.x, -renderCoord.y, -renderCoord.z);

    return newMatrix;
}

RectCoord MapCamera3d::getVisibleRect() {
    Vec2I sizeViewport = mapInterface->getRenderingContext()->getViewportSize();
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (cameraMode == ::MapCamera3dMode::POSE) {
        return getPoseRectFromViewport(sizeViewport, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    return getRectFromViewport(sizeViewport, focusPointPosition);
}

RectCoord MapCamera3d::getPaddingAdjustedVisibleRect() {
    Vec2I sizeViewport = mapInterface->getRenderingContext()->getViewportSize();
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (cameraMode == ::MapCamera3dMode::POSE) {
        return getPoseRectFromViewport(sizeViewport, paddingLeft, paddingTop, paddingRight, paddingBottom);
    }
    return getRectFromViewport(sizeViewport, getCenterPosition());
}

RectCoord MapCamera3d::getRectFromViewport(const Vec2I &sizeViewport, const Coord &center) {
    // TODO: Implement for Camera3D
    //    printf("Warning: getRectFromViewport incomplete logic.\n");
    return RectCoord(Coord(3857, 0, 0, 0), Coord(3857, 0, 0, 0));
    //    double zoomFactor = screenPixelAsRealMeterFactor * zoom;
    //
    //    double halfWidth = sizeViewport.x * 0.5 * zoomFactor;
    //    double halfHeight = sizeViewport.y * 0.5 * zoomFactor;
    //
    //    double sinAngle = sin(angle * M_PI / 180.0);
    //    double cosAngle = cos(angle * M_PI / 180.0);
    //
    //    double deltaX = std::abs(halfWidth * cosAngle) + std::abs(halfHeight * sinAngle);
    //    double deltaY = std::abs(halfWidth * sinAngle) + std::abs(halfHeight * cosAngle);
    //
    //    double topLeftX = center.x - deltaX;
    //    double topLeftY = center.y + deltaY;
    //    double bottomRightX = center.x + deltaX;
    //    double bottomRightY = center.y - deltaY;
    //
    //    Coord topLeft = Coord(center.systemIdentifier, topLeftX, topLeftY, center.z);
    //    Coord bottomRight = Coord(center.systemIdentifier, bottomRightX, bottomRightY, center.z);
    //    return RectCoord(topLeft, bottomRight);
}

void MapCamera3d::notifyListeners(const int &listenerType) {
    // TODO: Add back bounds listener as soon as visibleRect is implemented correctly
    // std::optional<RectCoord> visibleRect =
    //     (listenerType & ListenerType::BOUNDS) ? std::optional<RectCoord>(getVisibleRect()) : std::nullopt;

    //    std::optional<RectCoord> visibleRect = std::nullopt;

    double angle = this->angle;

    std::vector<float> viewMatrix;
    std::vector<float> projectionMatrix;
    float width = 0.0;
    float height = 0.0;
    float horizontalFov = 0.0;
    float verticalFov = 0.0;
    float focusPointAltitude = 0.0;
    auto focusPointPosition = Coord(0, 0.0, 0.0, 0.0);

    if (listenerType & ListenerType::BOUNDS) {
        bool validVpMatrix = false;
        {
            std::lock_guard<std::recursive_mutex> lock(matrixMutex);
            validVpMatrix = this->validVpMatrix;
        }
        if (!validVpMatrix) {
            updateMatrices(); // update matrices
        }
        {
            std::scoped_lock<std::recursive_mutex, std::recursive_mutex> lock(matrixMutex, paramMutex);

            viewMatrix = this->viewMatrix;
            projectionMatrix = this->projectionMatrix;
            horizontalFov = this->horizontalFov;
            verticalFov = this->verticalFov;
            focusPointPosition = cameraMode == ::MapCamera3dMode::POSE ? getPoseSurfacePosition()
                                                                : this->focusPointPosition;
            focusPointAltitude = focusPointPosition.z;
            std::optional<double> eyeTerrainMeters;
            if ((cameraMode == ::MapCamera3dMode::ORBIT || cameraMode == ::MapCamera3dMode::POSE) &&
                !terrainElevationProviders.empty() && lastCameraPosition) {
                // Listeners measure the eye's real height above the terrain under it, which can
                // differ from the orbit focus height or the pose surface position.
                eyeTerrainMeters = terrainElevationMeters(geographicFromCartesian(*lastCameraPosition + origin));
                if (eyeTerrainMeters) {
                    focusPointAltitude = static_cast<float>(*eyeTerrainMeters);
                }
            }
            // This publication is what a pending eye-state notification asked for.
            publishedCameraPosition = lastCameraPosition;
            publishedEyeTerrainMeters = eyeTerrainMeters;
            eyeStateNotifyPending = false;
        }

        Vec2I sizeViewport = mapInterface->getRenderingContext()->getViewportSize();
        width = sizeViewport.x;
        height = sizeViewport.y;
    }

    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    for (auto listener : listeners) {
        if (listenerType & (ListenerType::BOUNDS)) {
            // viewMatrix/projectionMatrix are already local copies taken under the matrix lock above,
            // and onCameraChange takes them by const reference, so cloning them again per listener was
            // two heap allocations per listener per notification for nothing.
            listener->onCameraChange(viewMatrix, projectionMatrix, origin, verticalFov, horizontalFov, width, height,
                                     focusPointAltitude, focusPointPosition, getZoom());
        }
        if (listenerType & ListenerType::ROTATION) {
            listener->onRotationChanged(angle);
        }
        if (listenerType & ListenerType::MAP_INTERACTION) {
            listener->onMapInteraction();
        }
    }

    if (listenerType & (ListenerType::BOUNDS | ListenerType::ROTATION)) {
        notifyTrackedCoordinates();
    }
}

void MapCamera3d::notifyTrackedCoordinates() {
    std::vector<std::shared_ptr<TrackedCoordinate>> activeTrackedCoordinates;

    {
        std::lock_guard<std::recursive_mutex> lock(trackedCoordinateMutex);
        auto iterator = trackedCoordinates.begin();
        while (iterator != trackedCoordinates.end()) {
            if (auto trackedCoordinate = iterator->lock()) {
                activeTrackedCoordinates.push_back(trackedCoordinate);
                ++iterator;
            } else {
                iterator = trackedCoordinates.erase(iterator);
            }
        }
    }

    for (const auto &trackedCoordinate : activeTrackedCoordinates) {
        trackedCoordinate->notifyScreenPositionChanged();
    }
}

bool MapCamera3d::onTouchDown(const ::Vec2F &posScreen) {
    if (!cameraZoomConfig.allowUserInteraction)
        return false;
    inertia = std::nullopt;
    if (cameraMode == ::MapCamera3dMode::POSE) {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        lastOnTouchDownPoint = posScreen;
        initialTouchDownPoint = posScreen;
        oneFingerTerrainAnchor = std::nullopt;
        return true;
    }

    auto pos = coordFromScreenPosition(posScreen);
    if (pos.systemIdentifier == -1) {
        lastOnTouchDownPoint = std::nullopt;
        lastOnTouchDownCoord = std::nullopt;
        oneFingerTerrainAnchor = std::nullopt;
        lastOnTouchDownFocusCoord = std::nullopt;
        lastOnTouchDownInverseVPMatrix.clear();
        return false;
    } else {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        lastOnTouchDownPoint = posScreen;
        initialTouchDownPoint = posScreen;
        lastOnTouchDownFocusCoord = focusPointPosition;

        // auto northPole = screenPosFromCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), 0, 90, 0));
        // auto southPole = screenPosFromCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), 0, -90, 0));
        lastOnTouchDownCoord = pos;
        // Freeze the actual terrain point until release, even if finer DEM tiles arrive.
        oneFingerTerrainAnchor = terrainElevationProviders.empty() ? std::nullopt
                                                                   : std::make_optional(gestureAnchorFromScreenPosition(posScreen));
        reverseLongitudeRotation = std::abs(std::remainder(focusPointPosition.x - lastOnTouchDownCoord->x, 360.0)) > 90;
        return true;
    }
}

bool MapCamera3d::onMove(const Vec2F &deltaScreen, bool confirmed, bool doubleClick) {
    if (!cameraZoomConfig.allowUserInteraction)
        return false;
    if (!config.moveEnabled || cameraFrozen || (lastOnTouchDownPoint == std::nullopt) || !lastOnTouchDownCoord ||
        !lastOnTouchDownFocusCoord) {
        if (cameraMode != ::MapCamera3dMode::POSE) {
            return false;
        }
    }

    if (cameraMode == ::MapCamera3dMode::POSE) {
        inertia = std::nullopt;
        {
            std::lock_guard<std::recursive_mutex> lock(paramMutex);
            poseCameraState.yawDegrees -= deltaScreen.x * 0.2f;
            poseCameraState.pitchDegrees = std::clamp(poseCameraState.pitchDegrees - deltaScreen.y * 0.15f, -89.0f, 89.0f);
            validVpMatrix = false;
            lastOnTouchDownPoint = lastOnTouchDownPoint.value_or(Vec2F(0, 0)) + deltaScreen;
        }
        notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
        mapInterface->invalidate();
        return true;
    }

    if (!config.moveEnabled || cameraFrozen || (lastOnTouchDownPoint == std::nullopt) || !lastOnTouchDownCoord ||
        !lastOnTouchDownFocusCoord) {
        return false;
    }

    inertia = std::nullopt;

    if (doubleClick) {
        double newZoom = zoom * (1.0 - (deltaScreen.y * 0.003));
        updateZoom(newZoom);

        if (initialTouchDownPoint) {
            // Force update of matrices for coordFromScreenPosition-call, ...
            updateMatrices();

            // ..., then find coordinate, that would be below middle-point
            auto newTouchDownCoord = coordFromScreenPosition(initialTouchDownPoint.value());

            // Rotate globe to keep initial coordinate at middle-point
            if (lastOnTouchDownCoord && lastOnTouchDownCoord->systemIdentifier != -1 && newTouchDownCoord.systemIdentifier != -1) {
                double dx = -(newTouchDownCoord.x - lastOnTouchDownCoord->x);
                double dy = -(newTouchDownCoord.y - lastOnTouchDownCoord->y);

                std::lock_guard<std::recursive_mutex> lock(paramMutex);

                focusPointPosition.x = focusPointPosition.x + dx;
                focusPointPosition.y = focusPointPosition.y + dy;

                focusPointPosition.x = std::fmod((focusPointPosition.x + 180 + 360), 360.0) - 180;
                focusPointPosition.y = std::clamp(focusPointPosition.y, -90.0, 90.0);
            }
        }

        clampCenterToPaddingCorrectedBounds();

        notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
        mapInterface->invalidate();
        return true;
    }

    Vec2F newScreenPos = lastOnTouchDownPoint.value() + deltaScreen;
    lastOnTouchDownPoint = newScreenPos;

    if (oneFingerTerrainAnchor && oneFingerTerrainAnchor->systemIdentifier != -1 &&
        std::isfinite(oneFingerTerrainAnchor->z) && oneFingerTerrainAnchor->z != 0.0) {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        const auto previousFocus = focusPointPosition;
        anchorGestureAtScreenPosition(*oneFingerTerrainAnchor, newScreenPos);
        const auto [adjustedPosition, adjustedZoom] = getBoundsCorrectedCoords(focusPointPosition, zoom);
        focusPointPosition = adjustedPosition;
        updateZoom(adjustedZoom);
        updateMatrices();

        const double dx = std::remainder(focusPointPosition.x - previousFocus.x, 360.0);
        const double dy = focusPointPosition.y - previousFocus.y;
        if (currentDragTimestamp == 0) {
            currentDragTimestamp = DateHelper::currentTimeMicros();
            currentDragVelocity = {0, 0};
        } else {
            const auto newTimestamp = DateHelper::currentTimeMicros();
            const auto deltaMcs = std::max(newTimestamp - currentDragTimestamp, MapCameraInertia::minimumInertiaDeltaMicroSeconds);
            const float averageFactor = currentDragVelocity.x == 0 && currentDragVelocity.y == 0 ? 1.0f : 0.5f;
            currentDragVelocity.x = (1 - averageFactor) * currentDragVelocity.x + averageFactor * dx / (deltaMcs / 16000.0);
            currentDragVelocity.y = (1 - averageFactor) * currentDragVelocity.y + averageFactor * dy / (deltaMcs / 16000.0);
            currentDragTimestamp = newTimestamp;
        }

        notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
        mapInterface->invalidate();
        return true;
    }

    auto newTouchDownCoord = coordFromScreenPosition(newScreenPos);

    if (newTouchDownCoord.systemIdentifier == -1) {
        return false;
    }

    std::lock_guard<std::recursive_mutex> lock(paramMutex);

    double dy = -(newTouchDownCoord.y - lastOnTouchDownCoord->y);
    bool newReverseLongitudeRotation = std::abs(std::remainder(focusPointPosition.x - newTouchDownCoord.x, 360.0)) > 90;
    if (!newReverseLongitudeRotation && reverseLongitudeRotation) {
        lastOnTouchDownCoord = newTouchDownCoord;
        reverseLongitudeRotation = false;
    }
    if (reverseLongitudeRotation) {
        dy *= -1;
    }

    Coord newFocusPointPosition = focusPointPosition;
    newFocusPointPosition.y = std::clamp(newFocusPointPosition.y + dy, -90.0, 90.0);
    newFocusPointPosition = std::get<0>(getBoundsCorrectedCoords(newFocusPointPosition, zoom));

    const auto temporaryMatrices = computeMatrices(newFocusPointPosition, true);
    if (!temporaryMatrices) {
        return false;
    }

    const auto &temporaryInverseVpMatrix = std::get<1>(*temporaryMatrices);
    const auto &temporaryOrigin = std::get<2>(*temporaryMatrices);
    newTouchDownCoord = coordFromScreenPosition(temporaryInverseVpMatrix, newScreenPos, temporaryOrigin);
    double dx = std::remainder(lastOnTouchDownCoord->x - newTouchDownCoord.x, 360.0);

    double tx = lastOnTouchDownPoint->x - initialTouchDownPoint->x;
    double ty = lastOnTouchDownPoint->y - initialTouchDownPoint->y;
    if (std::abs(newFocusPointPosition.y - 90) < 1.0 && -ty > std::abs(tx)) {
        dx = 0;
        lastOnTouchDownCoord = newTouchDownCoord;
    } else if (std::abs(newFocusPointPosition.y - 90) < 1.0 && ty > std::abs(tx)) {
        dx = 0;
        lastOnTouchDownCoord = newTouchDownCoord;
    }

    newFocusPointPosition.x = std::fmod(newFocusPointPosition.x + dx + 540.0, 360.0) - 180.0;
    const auto [adjustedPosition, adjustedZoom] = getBoundsCorrectedCoords(newFocusPointPosition, zoom);
    {
        std::lock_guard<std::recursive_mutex> matrixLock(matrixMutex);
        focusPointPosition = adjustedPosition;
        zoom = adjustedZoom;
        computeMatrices(focusPointPosition, false);
    }

    if (currentDragTimestamp == 0) {
        currentDragTimestamp = DateHelper::currentTimeMicros();
        currentDragVelocity.x = 0;
        currentDragVelocity.y = 0;
    } else {
        auto newTimestamp = DateHelper::currentTimeMicros();
        auto deltaMcs = std::max(newTimestamp - currentDragTimestamp, MapCameraInertia::minimumInertiaDeltaMicroSeconds);
        float averageFactor = currentDragVelocity.x == 0 && currentDragVelocity.y == 0 ? 1.0 : 0.5;
        currentDragVelocity.x = (1 - averageFactor) * currentDragVelocity.x + averageFactor * dx / (deltaMcs / 16000.0);
        currentDragVelocity.y = (1 - averageFactor) * currentDragVelocity.y + averageFactor * dy / (deltaMcs / 16000.0);
        currentDragTimestamp = newTimestamp;
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }

    return true;
}

bool MapCamera3d::onMoveComplete() {
    if (!cameraZoomConfig.allowUserInteraction || cameraFrozen)
        return false;
    setupInertia();
    return true;
}

bool MapCamera3d::onOneFingerDoubleClickMoveComplete() {
    if (!cameraZoomConfig.allowUserInteraction || cameraFrozen)
        return false;

    return true;
}

void MapCamera3d::setupInertia() {
    float velocityFactor =
        std::sqrt(currentDragVelocity.x * currentDragVelocity.x + currentDragVelocity.y * currentDragVelocity.y) / zoom;

    const double t1Factor = 1e-8;
    const double t2Factor = t1Factor / 100.0;

    double t1 = velocityFactor >= t1Factor ? 30.0 : 0.0;
    double t2 = velocityFactor >= t2Factor ? 200.0 : 0.0;

    inertia = MapCameraInertia(DateHelper::currentTimeMicros(), currentDragVelocity, t1, t2);
    currentDragVelocity = {0, 0};
    currentDragTimestamp = 0;
}

void MapCamera3d::inertiaStep() {
    if (inertia == std::nullopt) {
        return;
    }

    auto now = DateHelper::currentTimeMicros();
    double delta = (now - inertia->timestampStart) / 16000.0;
    double deltaPrev = (now - inertia->timestampUpdate) / 16000.0;

    if (delta >= inertia->t1 + inertia->t2) {
        inertia = std::nullopt;
        return;
    }

    float factor = std::pow(0.9, delta);
    if (delta > inertia->t1) {
        factor *= std::pow(0.6, delta - inertia->t1);
    }

    float xDiffMap = (inertia->velocity.x) * factor * deltaPrev;
    float yDiffMap = (inertia->velocity.y) * factor * deltaPrev;
    inertia->timestampUpdate = now;

    double longitude = focusPointPosition.x + xDiffMap;
    if (bounds.topLeft.x == mapCoordinateSystem.bounds.topLeft.x &&
        bounds.bottomRight.x == mapCoordinateSystem.bounds.bottomRight.x) {
        longitude = std::remainder(longitude, 360.0);
    }

    const auto [adjustedPosition, adjustedZoom] =
        getBoundsCorrectedCoords(Coord(focusPointPosition.systemIdentifier, longitude,
                                       focusPointPosition.y + yDiffMap, focusPointPosition.z),
                                 zoom);

    focusPointPosition.x = std::fmod((adjustedPosition.x + 180 + 360), 360.0) - 180;
    focusPointPosition.y = std::clamp(adjustedPosition.y, -90.0, 90.0);

    zoom = adjustedZoom;

    notifyListeners(ListenerType::BOUNDS);
    mapInterface->invalidate();
}

bool MapCamera3d::onDoubleClick(const ::Vec2F &posScreen) {
    if (!cameraZoomConfig.allowUserInteraction || !config.doubleClickZoomEnabled || cameraFrozen) {
        return false;
    }

    if (cameraMode == ::MapCamera3dMode::POSE) {
        setZoom(getZoom() / 2.0, false);
        notifyListeners(ListenerType::MAP_INTERACTION);
        return true;
    }

    {
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        inertia = std::nullopt;
    }

    auto targetZoom = zoom / 2;
    targetZoom = std::max(std::min(targetZoom, zoomMin), zoomMax);

    // Get initial coordinate at touch
    auto centerCoordBefore = coordFromScreenPosition(posScreen);

    // Force update of matrices with new zoom for coordFromScreenPosition-call, ...
    auto originalZoom = zoom;
    setZoom(targetZoom, false);
    updateMatrices();

    // ..., then find coordinate, that would be at touch
    auto centerCoordAfter = coordFromScreenPosition(posScreen);

    // Reset zoom before animation
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        setZoom(originalZoom, false);
    }
    updateMatrices();

    // Rotate globe to keep initial coordinate at touch
    if (centerCoordBefore.systemIdentifier != -1 && centerCoordAfter.systemIdentifier != -1) {
        double dx = (centerCoordBefore.x - centerCoordAfter.x);
        double dy = (centerCoordBefore.y - centerCoordAfter.y);

        auto position = focusPointPosition;
        position.x += dx;
        position.y += dy;

        position.x = std::fmod((position.x + 180 + 360), 360.0) - 180;
        position.y = std::clamp(position.y, -90.0, 90.0);

        moveToCenterPositionZoom(position, targetZoom, true);

    } else {
        setZoom(targetZoom, true);
    }

    notifyListeners(ListenerType::MAP_INTERACTION);
    return true;
}

bool MapCamera3d::onTwoFingerClick(const ::Vec2F &posScreen1, const ::Vec2F &posScreen2) {
    if (!cameraZoomConfig.allowUserInteraction || !config.doubleClickZoomEnabled || cameraFrozen)
        return false;

    if (cameraMode == ::MapCamera3dMode::POSE) {
        setZoom(getZoom() * 2.0, false);
        notifyListeners(ListenerType::MAP_INTERACTION);
        return true;
    }

    inertia = std::nullopt;

    auto targetZoom = zoom * 2;
    targetZoom = std::max(std::min(targetZoom, zoomMin), zoomMax);

    // Get initial coordinate below middle-point of fingers
    auto posScreen = (posScreen1 + posScreen2) / 2.0;
    auto centerCoordBefore = coordFromScreenPosition(posScreen);

    // Force update of matrices with new zoom for coordFromScreenPosition-call, ...
    auto originalZoom = zoom;
    setZoom(targetZoom, false);
    updateMatrices();

    // ..., then find coordinate, that would be below middle-point
    auto centerCoordAfter = coordFromScreenPosition(posScreen);

    // Reset zoom before animation
    setZoom(originalZoom, false);
    updateMatrices();

    // Rotate globe to keep initial coordinate at middle-point
    if (centerCoordBefore.systemIdentifier != -1 && centerCoordAfter.systemIdentifier != -1) {
        double dx = (centerCoordBefore.x - centerCoordAfter.x);
        double dy = (centerCoordBefore.y - centerCoordAfter.y);

        auto position = focusPointPosition;
        position.x += dx;
        position.y += dy;

        position.x = std::fmod((position.x + 180 + 360), 360.0) - 180;
        position.y = std::clamp(position.y, -90.0, 90.0);

        moveToCenterPositionZoom(position, targetZoom, true);

    } else {
        setZoom(targetZoom, true);
    }

    notifyListeners(ListenerType::MAP_INTERACTION);
    return true;
}

void MapCamera3d::clearTouch() {
    isRotationThresholdReached = false;
    rotationPossible = true;
    tempAngle = angle;
    startZoom = 0;
    lastTwoFingerScreenCenter = std::nullopt;
    lastOnTouchDownPoint = std::nullopt;
    lastOnTouchDownCoord = std::nullopt;
    oneFingerTerrainAnchor = std::nullopt;
}

bool MapCamera3d::onTwoFingerMove(const std::vector<::Vec2F> &posScreenOld, const std::vector<::Vec2F> &posScreenNew) {
    if (!cameraZoomConfig.allowUserInteraction || !config.twoFingerZoomEnabled || cameraFrozen)
        return false;

    if (posScreenOld.size() < 2 || posScreenNew.size() < 2 ||
        Vec2FHelper::distance(posScreenOld[0], posScreenOld[1]) == 0.0f ||
        Vec2FHelper::distance(posScreenNew[0], posScreenNew[1]) == 0.0f) {
        return false;
    }

    if (cameraMode == ::MapCamera3dMode::POSE) {
        if (posScreenOld.size() >= 2) {
            double scaleFactor =
                Vec2FHelper::distance(posScreenNew[0], posScreenNew[1]) / std::max(1.0f, Vec2FHelper::distance(posScreenOld[0], posScreenOld[1]));
            setZoom(getZoom() / scaleFactor, false);
            notifyListeners(ListenerType::MAP_INTERACTION);
            return true;
        }
        return false;
    }

    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    inertia = std::nullopt;

    if (posScreenOld.size() >= 2 && posScreenNew.size() >= 2) {

        double scaleFactor =
            Vec2FHelper::distance(posScreenNew[0], posScreenNew[1]) / Vec2FHelper::distance(posScreenOld[0], posScreenOld[1]);

        double newZoom = zoom / scaleFactor;

        if (startZoom == 0) {
            startZoom = zoom;

            // Compute initial middle-point
            // Coordinate at middle-point of fingers should stay at middle-point during zoom gesture
            auto screenCenterOld = (posScreenOld[0] + posScreenOld[1]) / 2.0;
            updateMatrices();
            lastOnTouchDownCoord = gestureAnchorFromScreenPosition(screenCenterOld);
        }
        if (newZoom > startZoom * ROTATION_LOCKING_FACTOR || newZoom < startZoom / ROTATION_LOCKING_FACTOR) {
            rotationPossible = false;
        }

        // Set new zoom
        updateZoom(newZoom);

        auto listenerType = ListenerType::BOUNDS | ListenerType::MAP_INTERACTION;
        if (config.rotationEnabled) {
            const double oldAngle = std::atan2(posScreenOld[0].x - posScreenOld[1].x, posScreenOld[0].y - posScreenOld[1].y);
            const double newAngle = std::atan2(posScreenNew[0].x - posScreenNew[1].x, posScreenNew[0].y - posScreenNew[1].y);
            const double deltaAngle = (oldAngle - newAngle) * 180.0 / M_PI;
            if (isRotationThresholdReached) {
                angle = std::fmod(angle + deltaAngle + 360.0, 360.0);
                listenerType |= ListenerType::ROTATION;
            } else {
                tempAngle = std::fmod(tempAngle + deltaAngle + 360.0, 360.0);
                const double diff = std::abs(std::remainder(tempAngle - angle, 360.0));
                if (diff >= ROTATION_THRESHOLD && rotationPossible) {
                    isRotationThresholdReached = true;
                }
            }
        }

        // Apply rotation before the geographic midpoint correction below, so the
        // same anchor is preserved for rotation, pinch zoom and two-finger panning.
        // Force update of matrices for coordFromScreenPosition-call, ...
        updateMatrices();

        // ..., then find coordinate, that would be below middle-point
        auto screenCenterNew = (posScreenNew[0] + posScreenNew[1]) / 2.0;
        lastTwoFingerScreenCenter = screenCenterNew;
        if (lastOnTouchDownCoord && lastOnTouchDownCoord->systemIdentifier != -1) {
            const auto previousFocus = focusPointPosition;
            anchorGestureAtScreenPosition(*lastOnTouchDownCoord, screenCenterNew);
            const double dx = std::remainder(focusPointPosition.x - previousFocus.x, 360.0);
            const double dy = focusPointPosition.y - previousFocus.y;

            if (currentDragTimestamp == 0) {
                currentDragTimestamp = DateHelper::currentTimeMicros();
                currentDragVelocity.x = 0;
                currentDragVelocity.y = 0;
            } else {
                int64_t newTimestamp = DateHelper::currentTimeMicros();
                int64_t deltaMcs = std::max(newTimestamp - currentDragTimestamp, MapCameraInertia::minimumInertiaDeltaMicroSeconds);
                float averageFactor = currentDragVelocity.x == 0 && currentDragVelocity.y == 0 ? 1.0 : 0.5;
                currentDragVelocity.x = (1 - averageFactor) * currentDragVelocity.x + averageFactor * dx / (deltaMcs / 16000.0);
                currentDragVelocity.y = (1 - averageFactor) * currentDragVelocity.y + averageFactor * dy / (deltaMcs / 16000.0);
                currentDragTimestamp = newTimestamp;
            }
        }

        const auto [adjPosition, adjZoom] = getBoundsCorrectedCoords(focusPointPosition, zoom);
        focusPointPosition = adjPosition;
        updateZoom(adjZoom);

        updateMatrices();
        notifyListeners(listenerType);
        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
    }
    return true;
}

bool MapCamera3d::onTwoFingerMoveComplete() {
    if (!cameraZoomConfig.allowUserInteraction || cameraMode == ::MapCamera3dMode::POSE) {
        return false;
    }

    if (config.snapToNorthEnabled && !cameraFrozen && (angle < ROTATION_LOCKING_ANGLE || angle > (360 - ROTATION_LOCKING_ANGLE))) {
        std::weak_ptr<MapCamera3d> weakSelf = std::static_pointer_cast<MapCamera3d>(shared_from_this());
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        rotationAnimation = std::make_shared<DoubleAnimation>(
            cameraZoomConfig.animationDurationMs, this->angle, angle < ROTATION_LOCKING_ANGLE ? 0 : 360,
            InterpolatorFunction::EaseInOut,
            [weakSelf](double angle) {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->angle = angle;
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                    selfPtr->notifyListeners(ListenerType::ROTATION | ListenerType::BOUNDS);
                }
            },
            [weakSelf] {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->angle = 0;
                    selfPtr->rotationAnimation = nullptr;
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                    selfPtr->notifyListeners(ListenerType::ROTATION | ListenerType::BOUNDS);
                }
            });
        rotationAnimation->start();
        auto mapInterface = this->mapInterface;
        if (mapInterface) {
            mapInterface->invalidate();
        }
        return true;
    }

    return false;
}

bool MapCamera3d::onScroll(const ::Vec2F &posScreen, float zoomFactor) {
    if (!cameraZoomConfig.allowUserInteraction || cameraFrozen) {
        return false;
    }

    if (cameraMode == MapCamera3dMode::POSE) {
        zoomFactor = std::clamp(zoomFactor, -500.0f, 500.0f);
        auto newZoom = getZoom() - (zoomFactor * getZoom() * 0.001);
        setZoom(newZoom, false);
        notifyListeners(ListenerType::MAP_INTERACTION);
        return true;
    }

    inertia = std::nullopt;

    zoomFactor = std::clamp(zoomFactor, -500.0f, 500.0f);
    auto newZoom = zoom - (zoomFactor * zoom * 0.001);
    auto scaleFactor = newZoom / zoom;

    newZoom = std::clamp(newZoom, zoomMax, zoomMin);

    Vec2I sizeViewport = mapInterface->getRenderingContext()->getViewportSize();
    auto centerScreen = Vec2F(sizeViewport.x * 0.5f, sizeViewport.y * 0.5f);

    auto targetScreenCenter = posScreen;
    auto targetCenterCoord = coordFromScreenPosition(targetScreenCenter);

    auto oldCenterCoord = coordFromScreenPosition(centerScreen);

    updateZoom(newZoom);
    updateMatrices();

    double dx = std::remainder(oldCenterCoord.x - targetCenterCoord.x, 360.0) * (scaleFactor - 1);
    double dy = (oldCenterCoord.y - targetCenterCoord.y) * (scaleFactor - 1);

    focusPointPosition.x = focusPointPosition.x + dx;
    focusPointPosition.y = focusPointPosition.y + dy;

    focusPointPosition.x = std::fmod((focusPointPosition.x + 180 + 360), 360.0) - 180;
    focusPointPosition.y = std::clamp(focusPointPosition.y, -90.0, 90.0);

    const auto [adjPosition, adjZoom] = getBoundsCorrectedCoords(focusPointPosition, newZoom);
    focusPointPosition = adjPosition;
    updateZoom(adjZoom);

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    mapInterface->invalidate();

    return true;
}

Coord MapCamera3d::coordFromScreenPosition(const ::Vec2F &posScreen) {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return coordFromScreenPosition(inverseVPMatrix, posScreen);
}

::Coord MapCamera3d::coordFromScreenPositionZoom(const ::Vec2F &posScreen, float zoom) {
    // TODO: fix
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    return coordFromScreenPosition(inverseVPMatrix, posScreen);
}

Coord MapCamera3d::coordFromScreenPosition(const std::vector<double> &inverseVPMatrix, const ::Vec2F &posScreen) {
    return coordFromScreenPosition(inverseVPMatrix, posScreen, origin);
}

Coord MapCamera3d::coordFromScreenPosition(const std::vector<double> &inverseVPMatrix, const ::Vec2F &posScreen,
                                           const Vec3D &origin) {
    return coordFromScreenPosition(inverseVPMatrix, posScreen, origin, 1.0);
}

Coord MapCamera3d::coordFromScreenPosition(const std::vector<double> &inverseVPMatrix, const ::Vec2F &posScreen,
                                           const Vec3D &origin, double sphereRadius) {
    auto viewport = mapInterface->getRenderingContext()->getViewportSize();

    // Two interior clip depths define the same picking ray in Metal and OpenGL.
    // Sampling z=1 can produce w=0 when the conservative float far plane is infinite.
    auto worldPosFrontVec =
        Vec4D(((double)posScreen.x / (double)viewport.x * 2.0 - 1), -((double)posScreen.y / (double)viewport.y * 2.0 - 1), 0, 1);

    auto worldPosBackVec =
        Vec4D(((double)posScreen.x / (double)viewport.x * 2.0 - 1), -((double)posScreen.y / (double)viewport.y * 2.0 - 1), 0.5, 1);

    const double rx = origin.x;
    const double ry = origin.y;
    const double rz = origin.z;

    worldPosFrontVec = MatrixD::multiply(inverseVPMatrix, worldPosFrontVec);
    auto worldPosFront = Vec3D((worldPosFrontVec.x / worldPosFrontVec.w) + rx, (worldPosFrontVec.y / worldPosFrontVec.w) + ry,
                               (worldPosFrontVec.z / worldPosFrontVec.w) + rz);

    worldPosBackVec = MatrixD::multiply(inverseVPMatrix, worldPosBackVec);
    auto worldPosBack = Vec3D((worldPosBackVec.x / worldPosBackVec.w) + rx, (worldPosBackVec.y / worldPosBackVec.w) + ry,
                              (worldPosBackVec.z / worldPosBackVec.w) + rz);

    bool didHit = false;
    auto point = MapCamera3DHelper::raySphereIntersection(worldPosFront, worldPosBack, Vec3D(0.0, 0.0, 0.0), sphereRadius, didHit);
    point.x = std::max(-sphereRadius, std::min(sphereRadius, point.x));
    point.y = std::max(-sphereRadius, std::min(sphereRadius, point.y));

    if (didHit) {
        double longitude = std::atan2(point.x, point.z) * 180 / M_PI - 90;
        if (longitude < -180) {
            longitude += 360;
        }
        double latitude = std::asin(point.y / sphereRadius) * 180 / M_PI;
        assert(!std::isnan(latitude) && !std::isnan(longitude));
        return Coord(CoordinateSystemIdentifiers::EPSG4326(), longitude, latitude, (sphereRadius - 1.0) * 6378137.0);
    } else {
        return Coord(-1, 0, 0, 0);
    }
}

Coord MapCamera3d::gestureAnchorFromScreenPosition(const Vec2F &screenPosition) {
    // Gestures cannot hold an anchor above the eye, so only search down to the ray's lowest point.
    const auto hit = terrainFromScreenPosition(screenPosition, false);
    return hit ? *hit : coordFromScreenPosition(screenPosition);
}

std::optional<Coord> MapCamera3d::terrainFromScreenPosition(const Vec2F &screenPosition, bool includeAboveEye) {
    // Snapshot the camera, since the render thread may update it during the search.
    Vec2I viewport(0, 0);
    std::vector<double> inverseVP;
    std::optional<Vec3D> eye;
    std::optional<Vec3D> renderOrigin;
    double exaggeration = 1.0;
    {
        std::scoped_lock<std::recursive_mutex, std::recursive_mutex> lock(matrixMutex, paramMutex);
        viewport = lastViewportSize;
        const auto liveViewport = mapInterface->getRenderingContext()->getViewportSize();
        // A resize can update the viewport before the camera rebuilds the projection.
        if (!validVpMatrix || terrainElevationProviders.empty() || !lastCameraPosition ||
            viewport.x <= 0 || viewport.y <= 0 || viewport.x != liveViewport.x || viewport.y != liveViewport.y) {
            return std::nullopt;
        }
        inverseVP = inverseVPMatrix;
        eye = lastCameraPosition;
        renderOrigin = origin;
        for (const auto &provider : terrainElevationProviders) {
            exaggeration = std::max(exaggeration, std::abs(provider->exaggeration));
        }
    }

    const double x = 2.0 * screenPosition.x / viewport.x - 1.0;
    const double y = 1.0 - 2.0 * screenPosition.y / viewport.y;
    const auto front = MatrixD::multiply(inverseVP, Vec4D(x, y, 0.0, 1.0));
    const auto back = MatrixD::multiply(inverseVP, Vec4D(x, y, 0.5, 1.0));
    const Vec3D frontPoint(front.x / front.w, front.y / front.w, front.z / front.w);
    const Vec3D backPoint(back.x / back.w, back.y / back.w, back.z / back.w);
    const auto direction = Vec3DHelper::normalize(backPoint - frontPoint);
    // Interior clip samples can lie below terrain. Move back to the eye along the
    // ray, preserving the screen offset of parallel rays in custom projections.
    const Vec3D start = frontPoint + direction * Vec3DHelper::dotProduct(*eye - frontPoint, direction) + *renderOrigin;
    const double along = Vec3DHelper::dotProduct(start, direction);
    const double startSquared = Vec3DHelper::dotProduct(start, start);
    constexpr double R = 6378137.0;

    // Bound the search to Earth's terrain shell (including ocean trenches), respecting
    // exaggeration. No texture readback or tile loading is triggered by picking.
    const double outerRadius = 1.0 + 10000.0 * exaggeration / R;
    const double innerRadius = 1.0 - 12000.0 * exaggeration / R;
    const double outerDiscriminant = along * along - startSquared + outerRadius * outerRadius;
    if (outerDiscriminant <= 0.0) {
        return std::nullopt; // Sky.
    }
    const double from = std::max(0.0, -along - std::sqrt(outerDiscriminant));
    const double innerDiscriminant = along * along - startSquared + innerRadius * innerRadius;
    // Distance at which the ray enters the inner sphere; negative if that is behind the eye.
    const double innerEntry = innerDiscriminant > 0.0 ? -along - std::sqrt(innerDiscriminant) : -1.0;
    double to;
    if (innerEntry > 0.0) {
        to = innerEntry;
    } else if (includeAboveEye) {
        to = -along + std::sqrt(outerDiscriminant); // Where the ray leaves the terrain shell.
    } else {
        to = -along; // The ray's lowest point.
    }
    if (!(to > from)) { // Also rejects NaN.
        return std::nullopt;
    }

    const auto clearance = [&](double distance) -> std::optional<double> {
        const auto point = geographicFromCartesian(start + direction * distance);
        const auto height = terrainElevationMeters(point);
        if (!height || !std::isfinite(*height)) {
            return std::nullopt;
        }
        return point.z - *height;
    };
    double previousDistance = from;
    auto previousClearance = clearance(from);
    std::optional<double> beforePreviousClearance;
    double beforePreviousDistance = from;
    // Keep near-camera steps small enough to hit narrow summits. Grow the step
    // with distance so distant rays remain bounded.
    for (int step = 0; step < 2048 && previousDistance < to; ++step) {
        const double metresFromShell = (previousDistance - from) * R;
        const double stepMetres = std::clamp(metresFromShell * 0.01, 1.0, 500.0);
        const double distance = std::min(to, previousDistance + stepMetres / R);
        const auto currentClearance = clearance(distance);
        if (previousClearance && currentClearance && *previousClearance >= 0.0 && *currentClearance <= 0.0) {
            double low = previousDistance;
            double high = distance;
            for (int iteration = 0; iteration < 16; ++iteration) {
                const double middle = (low + high) * 0.5;
                const auto value = clearance(middle);
                if (!value) {
                    return std::nullopt;
                }
                if (*value > 0.0) {
                    low = middle;
                } else {
                    high = middle;
                }
            }
            return geographicFromCartesian(start + direction * ((low + high) * 0.5));
        }
        // A summit silhouette can touch the ray without crossing it. Refine a
        // local clearance minimum before searching farther terrain behind it.
        if (beforePreviousClearance && previousClearance && currentClearance &&
            *previousClearance < *beforePreviousClearance && *previousClearance <= *currentClearance &&
            *previousClearance < 25.0) {
            double low = beforePreviousDistance;
            double high = distance;
            bool covered = true;
            for (int iteration = 0; iteration < 24; ++iteration) {
                const double left = low + (high - low) / 3.0;
                const double right = high - (high - low) / 3.0;
                const auto leftClearance = clearance(left);
                const auto rightClearance = clearance(right);
                if (!leftClearance || !rightClearance) {
                    covered = false;
                    break;
                }
                if (*leftClearance < *rightClearance) high = right;
                else low = left;
            }
            if (covered) {
                const double closest = (low + high) * 0.5;
                const auto closestClearance = clearance(closest);
                if (closestClearance && std::abs(*closestClearance) < 0.1) {
                    return geographicFromCartesian(start + direction * closest);
                }
            }
        }
        beforePreviousDistance = previousDistance;
        beforePreviousClearance = previousClearance;
        previousDistance = distance;
        previousClearance = currentClearance;
    }
    return std::nullopt;
}

void MapCamera3d::anchorGestureAtScreenPosition(const Coord &anchor, const Vec2F &screenPosition) {
    auto bestFocus = focusPointPosition;
    double bestError = std::numeric_limits<double>::infinity();
    const double radius = 1.0 + anchor.z / 6378137.0;
    for (int iteration = 0; iteration < 8; ++iteration) {
        const auto projected = screenPosFromCoord(anchor);
        const double error = std::hypot(projected.x - screenPosition.x, projected.y - screenPosition.y);
        if (!std::isfinite(error) || error >= bestError) {
            break;
        }
        bestFocus = focusPointPosition;
        bestError = error;
        if (error < 0.25) {
            break;
        }
        // Intersect at the frozen anchor's altitude, not at sea level. Repeating
        // the correction removes the perspective error of a single lon/lat offset.
        const auto hit = coordFromScreenPosition(inverseVPMatrix, screenPosition, origin, radius);
        if (hit.systemIdentifier == -1) {
            break;
        }
        focusPointPosition.x = std::remainder(focusPointPosition.x + std::remainder(anchor.x - hit.x, 360.0), 360.0);
        focusPointPosition.y = std::clamp(focusPointPosition.y + anchor.y - hit.y, -90.0, 90.0);
        updateMatrices();
    }
    focusPointPosition = bestFocus;
}

Vec3D MapCamera3d::cartesianFromCoord(const Coord &coord) const {
    Coord renderCoord = conversionHelper->convertToRenderSystem(coord);
    return {(renderCoord.z * sin(renderCoord.y) * cos(renderCoord.x)),
            (renderCoord.z * cos(renderCoord.y)),
            (-renderCoord.z * sin(renderCoord.y) * sin(renderCoord.x))};
}

Coord MapCamera3d::geographicFromCartesian(const Vec3D &absoluteCartesian) {
    constexpr double R = 6378137.0;
    const double length = Vec3DHelper::length(absoluteCartesian);
    const double latitude = std::asin(std::max(-1.0, std::min(1.0, absoluteCartesian.y / length))) * 180.0 / M_PI;
    double longitude = std::atan2(absoluteCartesian.x, absoluteCartesian.z) * 180.0 / M_PI - 90.0;
    if (longitude < -180.0) {
        longitude += 360.0;
    }
    const double altitudeMeters = (length - 1.0) * R;
    return Coord(CoordinateSystemIdentifiers::EPSG4326(), longitude, latitude, altitudeMeters);
}

std::optional<double> MapCamera3d::terrainElevationMeters(const Coord &geoPos) const {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    for (auto provider = terrainElevationProviders.rbegin(); provider != terrainElevationProviders.rend(); ++provider) {
        // A newer tile can have a GPU texture without a CPU grid. Sample the
        // highest-resolution grid that is actually ready, including a parent tile.
        const auto elevations = (*provider)->sampleElevations({geoPos});
        if (!elevations.empty() && std::isfinite(elevations.front())) {
            return elevations.front();
        }
    }
    return std::nullopt;
}

uint64_t MapCamera3d::terrainElevationDatasetRevision() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    return terrainElevationProvidersRevision;
}

uint64_t MapCamera3d::terrainElevationRevision() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    uint64_t revision = terrainElevationProvidersRevision;
    for (const auto &provider : terrainElevationProviders) {
        revision ^= provider->getRevision() + 0x9e3779b97f4a7c15ULL + (revision << 6) + (revision >> 2);
    }
    return revision;
}

std::shared_ptr<TerrainElevationReader> MapCamera3d::terrainElevationReader() const {
    std::vector<std::shared_ptr<Tiled2dMapElevationProvider>> providers;
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        providers.assign(terrainElevationProviders.rbegin(), terrainElevationProviders.rend());
    }
    return makeTerrainElevationReader(providers);
}

std::vector<ElevationTileReference> MapCamera3d::terrainElevationTiles() const {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    std::vector<ElevationTileReference> result;
    for (auto provider = terrainElevationProviders.rbegin(); provider != terrainElevationProviders.rend(); ++provider) {
        auto tiles = (*provider)->getElevationTiles();
        result.insert(result.end(), tiles.begin(), tiles.end());
    }
    return result;
}

Vec3D MapCamera3d::rotateVectorAroundAxis(const Vec3D &vector, const Vec3D &axis, double degrees) const {
    const auto normalizedAxis = Vec3DHelper::normalize(axis);
    const double radians = degrees * M_PI / 180.0;
    const double cosTheta = std::cos(radians);
    const double sinTheta = std::sin(radians);

    return vector * cosTheta + Vec3DHelper::crossProduct(normalizedAxis, vector) * sinTheta +
           normalizedAxis * (Vec3DHelper::dotProduct(normalizedAxis, vector) * (1.0 - cosTheta));
}

void MapCamera3d::getPoseBasis(const Coord &coord, Vec3D &east, Vec3D &north, Vec3D &up) const {
    const double epsilon = 0.001;
    const Coord surfaceCoord(CoordinateSystemIdentifiers::EPSG4326(), coord.x, coord.y, 0.0);
    const Coord eastCoord(CoordinateSystemIdentifiers::EPSG4326(), coord.x + epsilon, coord.y, 0.0);
    const Coord northCoord(CoordinateSystemIdentifiers::EPSG4326(), coord.x, std::clamp(coord.y + epsilon, -89.999, 89.999), 0.0);

    const auto surface = cartesianFromCoord(surfaceCoord);
    up = Vec3DHelper::normalize(surface);
    east = Vec3DHelper::normalize(cartesianFromCoord(eastCoord) - surface);
    north = Vec3DHelper::normalize(Vec3DHelper::crossProduct(up, east));
    east = Vec3DHelper::normalize(Vec3DHelper::crossProduct(north, up));
}

Coord MapCamera3d::getPoseCenterPosition(const Vec2I &sizeViewport) {
    if (sizeViewport.x <= 0 || sizeViewport.y <= 0) {
        return getPoseSurfacePosition();
    }

    const auto center = Vec2F(sizeViewport.x * 0.5f, sizeViewport.y * 0.5f);
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    auto centerCoord = coordFromScreenPosition(inverseVPMatrix, center, origin);
    return centerCoord.systemIdentifier == -1 ? getPoseSurfacePosition() : centerCoord;
}

Coord MapCamera3d::getPoseSurfacePosition() const {
    const auto cameraWorld = cartesianFromCoord(poseCameraState.position);
    const auto up = Vec3DHelper::normalize(cameraWorld);
    double longitude = std::atan2(up.x, up.z) * 180.0 / M_PI - 90.0;
    if (longitude < -180.0) longitude += 360.0;
    if (longitude > 180.0) longitude -= 360.0;
    const double latitude = std::asin(std::clamp(up.y, -1.0, 1.0)) * 180.0 / M_PI;
    return Coord(CoordinateSystemIdentifiers::EPSG4326(), longitude, latitude, 0.0);
}

double MapCamera3d::getPoseDerivedZoom(const Vec2I &sizeViewport) {
    if (sizeViewport.x <= 0 || sizeViewport.y <= 0) {
        return zoom;
    }

    const auto centerCoord = getPoseCenterPosition(sizeViewport);
    const auto cameraWorld = cartesianFromCoord(poseCameraState.position);
    const auto centerWorld = cartesianFromCoord(centerCoord);
    const auto centerDistanceMeters = std::max(1.0, Vec3DHelper::length(cameraWorld - centerWorld) * 6378137.0);
    // The center ray intersects the sea-level sphere (or misses it near the horizon).
    // Its distance is not a useful ground scale for a pose just above elevated terrain:
    // vector styles and tile levels would suddenly drop when the view turns horizontal.
    double terrainHeightMeters;
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        const auto revision = terrainElevationRevision();
        if (!poseZoomElevationPosition || poseZoomElevationPosition->x != poseCameraState.position.x ||
            poseZoomElevationPosition->y != poseCameraState.position.y || poseZoomElevationRevision != revision) {
            poseZoomElevationMeters = terrainElevationMeters(poseCameraState.position).value_or(0.0);
            poseZoomElevationPosition = poseCameraState.position;
            poseZoomElevationRevision = revision;
        }
        terrainHeightMeters = poseZoomElevationMeters;
    }
    const auto groundClearanceMeters = std::max(1.0, poseCameraState.position.z - terrainHeightMeters);
    const auto distanceMeters = std::min(centerDistanceMeters, 2.0 * groundClearanceMeters);
    const auto aspect = std::max(0.1, double(sizeViewport.x) / double(sizeViewport.y));
    const auto verticalFovRadians = double(poseCameraState.verticalFovDegrees) * M_PI / 180.0;
    const auto horizontalFovRadians = 2.0 * std::atan(std::tan(verticalFovRadians / 2.0) * aspect);
    const auto halfViewportMeters = std::tan(horizontalFovRadians / 2.0) * distanceMeters;
    const auto pixelsPerMeter = this->screenDensityPpi / 0.0254;
    return (halfViewportMeters * 2.0) * pixelsPerMeter / std::max(1, sizeViewport.x);
}

RectCoord MapCamera3d::getPoseRectFromViewport(const Vec2I &sizeViewport, float insetLeft, float insetTop, float insetRight, float insetBottom) {
    if (sizeViewport.x <= 0 || sizeViewport.y <= 0) {
        return RectCoord(poseCameraState.position, poseCameraState.position);
    }

    if (!validVpMatrix) {
        updateMatrices();
    }

    std::vector<Coord> samples;
    samples.reserve(25);

    const float left = insetLeft;
    const float top = insetTop;
    const float right = std::max(left, float(sizeViewport.x) - insetRight);
    const float bottom = std::max(top, float(sizeViewport.y) - insetBottom);

    const std::array<float, 5> sampleFractions = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};

    Coord centerSample = poseCameraState.position;
    bool hasCenterSample = false;

    {
        std::lock_guard<std::recursive_mutex> lock(matrixMutex);
        for (const auto xFraction : sampleFractions) {
            for (const auto yFraction : sampleFractions) {
                const auto point = Vec2F(left + (right - left) * xFraction, top + (bottom - top) * yFraction);
                auto coord = coordFromScreenPosition(inverseVPMatrix, point, origin);
                if (coord.systemIdentifier != -1) {
                    samples.push_back(coord);
                    if (!hasCenterSample && std::abs(xFraction - 0.5f) < 0.001f && std::abs(yFraction - 0.5f) < 0.001f) {
                        centerSample = coord;
                        hasCenterSample = true;
                    }
                }
            }
        }
    }

    if (samples.empty()) {
        return RectCoord(poseCameraState.position, poseCameraState.position);
    }

    double centerLon = hasCenterSample ? centerSample.x : samples.front().x;
    double minLon = centerLon;
    double maxLon = centerLon;
    double minLat = samples.front().y;
    double maxLat = samples.front().y;

    for (auto sample : samples) {
        while (sample.x - centerLon > 180.0) sample.x -= 360.0;
        while (sample.x - centerLon < -180.0) sample.x += 360.0;
        minLon = std::min(minLon, sample.x);
        maxLon = std::max(maxLon, sample.x);
        minLat = std::min(minLat, sample.y);
        maxLat = std::max(maxLat, sample.y);
    }

    auto wrapLongitude = [](double lon) {
        while (lon > 180.0) lon -= 360.0;
        while (lon < -180.0) lon += 360.0;
        return lon;
    };

    return RectCoord(Coord(CoordinateSystemIdentifiers::EPSG4326(), wrapLongitude(minLon), maxLat, 0.0),
                     Coord(CoordinateSystemIdentifiers::EPSG4326(), wrapLongitude(maxLon), minLat, 0.0));
}

bool MapCamera3d::gluInvertMatrix(const std::vector<double> &m, std::vector<double> &invOut) {

    if (m.size() != 16 || invOut.size() != 16) {
        return false;
    }

    double inv[16], det;
    int i;

    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] -
             m[13] * m[7] * m[10];

    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] +
             m[12] * m[7] * m[10];

    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] -
             m[12] * m[7] * m[9];

    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] +
              m[12] * m[6] * m[9];

    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] +
             m[13] * m[3] * m[10];

    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] -
             m[12] * m[3] * m[10];

    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] +
             m[12] * m[3] * m[9];

    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] -
              m[12] * m[2] * m[9];

    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] -
             m[13] * m[3] * m[6];

    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] +
             m[12] * m[3] * m[6];

    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] -
              m[12] * m[3] * m[5];

    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] +
              m[12] * m[2] * m[5];

    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] +
             m[9] * m[3] * m[6];

    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] -
             m[8] * m[3] * m[6];

    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] +
              m[8] * m[3] * m[5];

    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] -
              m[8] * m[2] * m[5];

    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];

    if (det == 0)
        return false;

    det = 1.0 / det;

    for (i = 0; i < 16; i++)
        invOut[i] = inv[i] * det;

    return true;
}

::Vec2F MapCamera3d::screenPosFromCoord(const Coord &coord) {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return Vec2F(0.0, 0.0);
    }
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    Vec2I sizeViewport = renderingContext->getViewportSize();
    if (validVpMatrix && sizeViewport.x != 0 && sizeViewport.y != 0) {
        auto coordCartesian = convertToCartesianCoordinates(coord);
        return screenPosFromCartesianCoord(coordCartesian, sizeViewport);
    }

    return Vec2F(0.0, 0.0);
}

Vec2F MapCamera3d::screenPosFromCartesianCoord(const Vec3D &coord, const Vec2I &sizeViewport) {
    const auto &cc = Vec4D(coord.x - origin.x, coord.y - origin.y, coord.z - origin.z, 1.0);
    return screenPosFromCartesianCoord(cc, sizeViewport);
}

Vec2F MapCamera3d::screenPosFromCartesianCoord(const Vec4D &coord, const Vec2I &sizeViewport) {
    std::lock_guard<std::recursive_mutex> lock(matrixMutex);
    if (validVpMatrix) {
        const auto &projected = projectedPoint(coord);

        // Map from [-1, 1] to screenPixels, with (0,0) being the top left corner
        double screenXDiffToCenter = projected.x * sizeViewport.x / 2.0;
        double screenYDiffToCenter = projected.y * sizeViewport.y / 2.0;

        double posScreenX = screenXDiffToCenter + ((double)sizeViewport.x / 2.0);
        double posScreenY = ((double)sizeViewport.y / 2.0) - screenYDiffToCenter;

        return Vec2F(posScreenX, posScreenY);
    }

    return Vec2F(0.0, 0.0);
}

::Vec2F MapCamera3d::screenPosFromCoordZoom(const ::Coord &coord, float zoom) {
    // TODO: fix
    return screenPosFromCoord(coord);
}

// padding in percentage, where 1.0 = rect is half of full width and height
bool MapCamera3d::coordIsVisibleOnScreen(const ::Coord &coord, float paddingPc) {
    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;
    if (!renderingContext) {
        return false;
    }

    // 1. Check that coordinate is not on the back of the globe
    if (!coordIsOnFrontHalfOfGlobe(coord) || coordIsFarAwayFromFocusPoint(coord)) {
        return false;
    }

    // 2. Check that coordinate is in bounds of viewport
    auto screenPos = screenPosFromCoord(coord);

    Vec2I sizeViewport = renderingContext->getViewportSize();
    auto minX = (sizeViewport.x + paddingLeft) * paddingPc * 0.5;
    auto maxX = (sizeViewport.x - paddingRight) - minX;
    auto minY = (sizeViewport.y + paddingTop) * paddingPc * 0.5;
    auto maxY = (sizeViewport.y - paddingBottom) - minY;

    if (sizeViewport.x != 0 && sizeViewport.y != 0) {
        return screenPos.x >= minX && screenPos.x <= maxX && screenPos.y >= minY && screenPos.y <= maxY;
    } else {
        return false;
    }
}

bool MapCamera3d::coordIsFarAwayFromFocusPoint(const ::Coord &coord) {
    const auto coordinateConverter = CoordinateConversionHelperInterface::independentInstance();
    Coord wgsC1 = coordinateConverter->convert(CoordinateSystemIdentifiers::EPSG4326(), getCenterPosition());
    Coord wgsC2 = coordinateConverter->convert(CoordinateSystemIdentifiers::EPSG4326(), coord);

    const double R = 6371; // Radius of the earth in meters
    double latDistance = (wgsC2.y - wgsC1.y) * M_PI / 180.0;
    double lonDistance = (wgsC2.x - wgsC1.x) * M_PI / 180.0;
    double a = std::sin(latDistance / 2) * std::sin(latDistance / 2) + std::cos(wgsC1.y * M_PI / 180.0) *
                                                                           std::cos(wgsC2.y * M_PI / 180.0) *
                                                                           std::sin(lonDistance / 2) * std::sin(lonDistance / 2);
    double c = 2 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
    return R * c > 4000;
}

bool MapCamera3d::coordIsOnFrontHalfOfGlobe(Coord coord) {
    // Coordinate is on front half of the globe if the projected z-value is in front
    // of the projected z-value of the globe center

    const auto coordCartesian = convertToCartesianCoordinates(coord);
    const auto projectedCoord = projectedPoint(coordCartesian);

    const auto projectedCenter = projectedPoint({-origin.x, -origin.y, -origin.z, 1});

    bool isInFront = projectedCoord.z <= projectedCenter.z;

    return isInFront;
}

Vec4D MapCamera3d::convertToCartesianCoordinates(const Coord &coord) const {
    Coord renderCoord = conversionHelper->convertToRenderSystem(coord);

    return {(renderCoord.z * sin(renderCoord.y) * cos(renderCoord.x)) - origin.x, (renderCoord.z * cos(renderCoord.y)) - origin.y,
            (-renderCoord.z * sin(renderCoord.y) * sin(renderCoord.x)) - origin.z, 1.0};
}

// Point given in cartesian coordinates, where (0,0,0) is the center of the globe
Vec4D MapCamera3d::projectedPoint(const Vec4D &point) const {
    auto projected = MatrixD::multiply(vpMatrixD, point);

    auto w = projected.w;
    projected.x /= w; // percentage in x direction in [-1, 1], 0 being the center of the screen)
    projected.y /= w; // percentage in y direction in [-1, 1], 0 being the center of the screen)
    projected.z /= w; // percentage in z direction in [-1, 1], 0 being the center of the screen)
    projected.w = 1.0;

    return projected;
}

double MapCamera3d::mapUnitsFromPixels(double distancePx) { return distancePx * screenPixelAsRealMeterFactor * zoom; }

double MapCamera3d::getScalingFactor() {
    std::lock_guard<std::recursive_mutex> writeLock(matrixMutex);
    return lastScalingFactor;
}

void MapCamera3d::setMinZoom(double zoomMin) {
    this->zoomMin = zoomMin;
    if (zoom > zoomMin) {
        updateZoom(zoomMin);
    }
    auto mapInterface = this->mapInterface;
    if (!mapInterface) {
        return;
    }

    mapInterface->invalidate();
}

void MapCamera3d::setMaxZoom(double zoomMax) {
    this->zoomMax = zoomMax;
    if (zoom < zoomMax) {
        updateZoom(zoomMax);
    }
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

double MapCamera3d::getMinZoom() { return zoomMin; }

double MapCamera3d::getMaxZoom() { return zoomMax; }

void MapCamera3d::setBounds(const RectCoord &bounds) {
    RectCoord boundsMapSpace = conversionHelper->convertRect(mapCoordinateSystem.identifier, bounds);
    this->bounds = boundsMapSpace;

    const auto [adjPosition, adjZoom] = getBoundsCorrectedCoords(focusPointPosition, zoom);
    focusPointPosition = adjPosition;
    zoom = adjZoom;

    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

RectCoord MapCamera3d::getBounds() { return bounds; }

bool MapCamera3d::isInBounds(const Coord &coords) {
    Coord mapCoords = conversionHelper->convert(mapCoordinateSystem.identifier, coords);

    auto const bounds = this->bounds;

    double minHor = std::min(bounds.topLeft.x, bounds.bottomRight.x);
    double maxHor = std::max(bounds.topLeft.x, bounds.bottomRight.x);
    double minVert = std::min(bounds.topLeft.y, bounds.bottomRight.y);
    double maxVert = std::max(bounds.topLeft.y, bounds.bottomRight.y);

    return mapCoords.x <= maxHor && mapCoords.x >= minHor && mapCoords.y <= maxVert && mapCoords.y >= minVert;
}

Coord MapCamera3d::adjustCoordForPadding(const Coord &coords, double targetZoom) {
    Coord coordinates = conversionHelper->convert(focusPointPosition.systemIdentifier, coords);

    auto adjustedZoom = std::clamp(targetZoom, zoomMax, zoomMin);

    Vec2D padVec = Vec2D(0.5 * (paddingRight - paddingLeft) * screenPixelAsRealMeterFactor * adjustedZoom,
                         0.5 * (paddingTop - paddingBottom) * screenPixelAsRealMeterFactor * adjustedZoom);
    Vec2D rotPadVec = Vec2DHelper::rotate(padVec, Vec2D(0.0, 0.0), angle);
    coordinates.x += rotPadVec.x;
    coordinates.y += rotPadVec.y;

    return coordinates;
}

RectCoord MapCamera3d::getPaddingCorrectedBounds(double zoom) {
    double const factor = screenPixelAsRealMeterFactor * zoom;

    double const addRight = (mapSystemRtl ? -1.0 : 1.0) * paddingRight * factor;
    double const addLeft = (mapSystemRtl ? 1.0 : -1.0) * paddingLeft * factor;
    double const addTop = (mapSystemTtb ? -1.0 : 1.0) * paddingTop * factor;
    double const addBottom = (mapSystemTtb ? 1.0 : -1.0) * paddingBottom * factor;

    // new top left and bottom right
    const auto &id = bounds.topLeft.systemIdentifier;
    Coord tl = Coord(id, bounds.topLeft.x + addLeft, bounds.topLeft.y + addTop, bounds.topLeft.z);
    Coord br = Coord(id, bounds.bottomRight.x + addRight, bounds.bottomRight.y + addBottom, bounds.bottomRight.z);

    return RectCoord(tl, br);
}

std::tuple<Coord, double> MapCamera3d::getBoundsCorrectedCoords(const Coord &position, double zoom) {
    // TODO: Take into account 'boundsRestrictWholeVisibleRect', which not only
    // clamps the cameraCenter, but the entire viewport. First step for example without rotation

    const auto &id = position.systemIdentifier;

    Coord topLeft = conversionHelper->convert(id, bounds.topLeft);
    Coord bottomRight = conversionHelper->convert(id, bounds.bottomRight);

    Coord clampedPosition =
        Coord(id, std::clamp(position.x, std::min(topLeft.x, bottomRight.x), std::max(topLeft.x, bottomRight.x)),
              std::clamp(position.y, std::min(topLeft.y, bottomRight.y), std::max(topLeft.y, bottomRight.y)), position.z);

    assert(clampedPosition.systemIdentifier == 4326);
    return {clampedPosition, zoom};
}

void MapCamera3d::setRotationEnabled(bool enabled) { config.rotationEnabled = enabled; }

void MapCamera3d::setSnapToNorthEnabled(bool enabled) { config.snapToNorthEnabled = enabled; }

void MapCamera3d::setBoundsRestrictWholeVisibleRect(bool enabled) {
    config.boundsRestrictWholeVisibleRect = enabled;
    clampCenterToPaddingCorrectedBounds();
}

void MapCamera3d::clampCenterToPaddingCorrectedBounds() {
    const auto [newPosition, newZoom] =
        getBoundsCorrectedCoords(Coord(focusPointPosition.systemIdentifier, std::fmod(focusPointPosition.x + 540.0, 360.0) - 180.0,
                                       focusPointPosition.y, focusPointPosition.z),
                                 zoom);
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    focusPointPosition = newPosition;
    zoom = newZoom;
}

float MapCamera3d::getScreenDensityPpi() { return screenDensityPpi; }

std::shared_ptr<MapCamera3dInterface> MapCamera3d::asMapCamera3d() { return shared_from_this(); }

::MapCamera3dMode MapCamera3d::getCameraMode() { return cameraMode; }

void MapCamera3d::setCameraMode(::MapCamera3dMode mode) {
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        if (mode != ::MapCamera3dMode::POSE && customProjectionMatrixIsPoseScoped) {
            customProjectionMatrixEnabled = false;
            customProjectionMatrixIsPoseScoped = false;
        }
        cameraMode = mode;
        validVpMatrix = false;
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

bool MapCamera3d::isPoseCameraActive() { return cameraMode == ::MapCamera3dMode::POSE; }

void MapCamera3d::setPoseCamera(const ::Coord &position, float yawDegrees, float pitchDegrees, float rollDegrees,
                                float verticalFovDegrees) {
    setPoseCameraState(position, yawDegrees, pitchDegrees, rollDegrees, verticalFovDegrees, nullptr);
}

void MapCamera3d::setPoseCameraWithProjection(const ::Coord &position, float yawDegrees, float pitchDegrees, float rollDegrees,
                                              float verticalFovDegrees, const std::vector<float> &projectionMatrix) {
    if (projectionMatrix.size() != 16) {
        return;
    }
    setPoseCameraState(position, yawDegrees, pitchDegrees, rollDegrees, verticalFovDegrees, &projectionMatrix);
}

void MapCamera3d::setPoseCameraState(const ::Coord &position, float yawDegrees, float pitchDegrees, float rollDegrees,
                                     float verticalFovDegrees, const std::vector<float> *projectionMatrix) {
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        poseCameraState.position = conversionHelper->convert(CoordinateSystemIdentifiers::EPSG4326(), position);
        poseCameraState.yawDegrees = yawDegrees;
        poseCameraState.pitchDegrees = std::clamp(pitchDegrees, -89.0f, 89.0f);
        poseCameraState.rollDegrees = rollDegrees;
        poseCameraState.verticalFovDegrees = std::clamp(verticalFovDegrees, 1.0f, 140.0f);
        cameraMode = ::MapCamera3dMode::POSE;
        customViewMatrixEnabled = false;
        customProjectionMatrixEnabled = projectionMatrix != nullptr;
        customProjectionMatrixIsPoseScoped = projectionMatrix != nullptr;
        if (projectionMatrix) {
            customProjectionMatrix.assign(projectionMatrix->begin(), projectionMatrix->end());
        }
        validVpMatrix = false;
        clampPoseAltitudeToTerrain();
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void MapCamera3d::clearPoseCamera() { setCameraMode(::MapCamera3dMode::ORBIT); }

std::optional<::Coord> MapCamera3d::getPoseCameraPosition() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (cameraMode != ::MapCamera3dMode::POSE) {
        return std::nullopt;
    }
    return poseCameraState.position;
}

void MapCamera3d::setDepthRenderingRequired(const void *owner, bool required) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    const bool previouslyRequired = !depthRenderingOwners.empty();
    if (required) {
        depthRenderingOwners.insert(owner);
    } else {
        depthRenderingOwners.erase(owner);
    }
    if (previouslyRequired != !depthRenderingOwners.empty()) {
        validVpMatrix = false;
        depthRenderingNotifyPending.store(true);
    }
}

void MapCamera3d::setTerrainElevationProvider(const std::shared_ptr<Tiled2dMapElevationProvider> &provider) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    terrainElevationProviders.erase(std::remove(terrainElevationProviders.begin(), terrainElevationProviders.end(), provider),
                                    terrainElevationProviders.end());
    terrainElevationProviders.push_back(provider);
    ++terrainElevationProvidersRevision;
}

void MapCamera3d::clearTerrainElevationProvider(const std::shared_ptr<Tiled2dMapElevationProvider> &provider) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    terrainElevationProviders.erase(std::remove(terrainElevationProviders.begin(), terrainElevationProviders.end(), provider),
                                    terrainElevationProviders.end());
    ++terrainElevationProvidersRevision;
}

std::optional<double> MapCamera3d::orbitFocusLiftMeters() const {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (cameraMode != ::MapCamera3dMode::ORBIT || depthRenderingOwners.empty() || terrainElevationProviders.empty()) {
        return std::nullopt;
    }
    return orbitFocusTerrainMeters;
}

void MapCamera3d::updateOrbitFocusTerrain() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    const int64_t now = DateHelper::currentTimeMicros();
    const int64_t previousUpdate = orbitFocusTerrainUpdateMicros;
    orbitFocusTerrainUpdateMicros = now;
    if (cameraMode != ::MapCamera3dMode::ORBIT || depthRenderingOwners.empty() || terrainElevationProviders.empty()) {
        orbitFocusTerrainMeters = std::nullopt;
        orbitFocusTerrainSamplePosition = std::nullopt;
        orbitFocusTerrainSampleSource = std::nullopt;
        return;
    }
    // Only the DEM sample is cached; the smoothing below still advances every update.
    const auto revision = terrainElevationRevision();
    const bool focusMoved = !orbitFocusTerrainSamplePosition || orbitFocusTerrainSamplePosition->x != focusPointPosition.x ||
                            orbitFocusTerrainSamplePosition->y != focusPointPosition.y;
    if (focusMoved || orbitFocusTerrainSampleRevision != revision) {
        const Coord samplePosition(CoordinateSystemIdentifiers::EPSG4326(), focusPointPosition.x, focusPointPosition.y, 0.0);
        std::optional<double> sampleMeters;
        std::optional<OrbitFocusTerrainSampleSource> sampleSource;
        size_t priority = 0;
        for (auto provider = terrainElevationProviders.rbegin(); provider != terrainElevationProviders.rend(); ++provider, ++priority) {
            if (const auto sample = (*provider)->sampleElevation(samplePosition)) {
                sampleMeters = sample->meters;
                sampleSource = OrbitFocusTerrainSampleSource{priority, sample->zoomIdentifier};
                break;
            }
        }
        const bool sameDataset = !focusMoved && orbitFocusTerrainSampleDatasetRevision == terrainElevationProvidersRevision;
        const auto &previous = orbitFocusTerrainSampleSource;
        const bool coarser = sameDataset && previous &&
                             (!sampleSource || sampleSource->providerPriority > previous->providerPriority ||
                              (sampleSource->providerPriority == previous->providerPriority &&
                               sampleSource->zoomIdentifier < previous->zoomIdentifier));
        if (!coarser) {
            orbitFocusTerrainSampleMeters = sampleMeters;
            orbitFocusTerrainSampleSource = sampleSource;
        }
        orbitFocusTerrainSamplePosition = samplePosition;
        orbitFocusTerrainSampleRevision = revision;
        orbitFocusTerrainSampleDatasetRevision = terrainElevationProvidersRevision;
    }
    const auto target = orbitFocusTerrainSampleMeters;
    if (!target) {
        // Keep the last height while the DEM under a new focus is still loading.
        return;
    }
    if (!orbitFocusTerrainMeters) {
        orbitFocusTerrainMeters = *target;
        return;
    }
    const double elapsedSeconds = std::clamp((now - previousUpdate) / 1'000'000.0, 0.0, 1.0);
    const double blend = 1.0 - std::exp(-elapsedSeconds / orbitFocusTerrainSmoothingSeconds);
    double next = *orbitFocusTerrainMeters + (*target - *orbitFocusTerrainMeters) * blend;
    constexpr double settledMeters = 0.05;
    if (std::abs(*target - next) < settledMeters) {
        next = *target;
    }
    orbitFocusTerrainMeters = next;
    if (next != *target) {
        // Keep rendering until the focus height has settled.
        if (auto mapInterface = this->mapInterface) {
            mapInterface->invalidate();
        }
    }
}

void MapCamera3d::setMinimumTerrainClearanceMeters(double meters) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    minimumClearanceMeters = meters;
}

bool MapCamera3d::clampPoseAltitudeToTerrain() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (terrainElevationProviders.empty() || poseCameraState.position.z >= terrainActivationAltitudeMeters) {
        return false;
    }
    const auto terrainElevation = terrainElevationMeters(poseCameraState.position);
    if (!terrainElevation) {
        return false;
    }
    const double minimumAltitude = *terrainElevation + minimumClearanceMeters;
    if (poseCameraState.position.z < minimumAltitude) {
        poseCameraState.position.z = minimumAltitude;
        return true;
    }
    return false;
}

bool MapCamera3d::isTiltGestureEnabled() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    return cameraZoomConfig.allowUserInteraction && minPitchDegrees && maxPitchDegrees && *minPitchDegrees < *maxPitchDegrees && !cameraFrozen &&
           cameraMode != MapCamera3dMode::POSE && !customViewMatrixEnabled;
}

void MapCamera3d::applyTiltGesture(float deltaPoints) {
    if (std::isfinite(deltaPoints) && deltaPoints != 0 && isTiltGestureEnabled()) {
        setPitch(getPitch() - deltaPoints * 0.2f);
        notifyListeners(ListenerType::MAP_INTERACTION);
    }
}

void MapCamera3d::setVerticalFieldOfView(std::optional<float> degrees) {
    if (degrees && (!std::isfinite(*degrees) || *degrees < 1 || *degrees > 120)) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        if (orbitVerticalFieldOfView == degrees) {
            return;
        }
        orbitVerticalFieldOfView = degrees;
        validVpMatrix = false;
    }
    notifyListeners(ListenerType::BOUNDS);
    mapInterface->invalidate();
}

std::optional<float> MapCamera3d::getVerticalFieldOfView() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    return orbitVerticalFieldOfView;
}

void MapCamera3d::setPitchLimits(std::optional<float> minPitchDegrees, std::optional<float> maxPitchDegrees) {
    if (minPitchDegrees.has_value() != maxPitchDegrees.has_value() ||
        (minPitchDegrees && (!std::isfinite(*minPitchDegrees) || !std::isfinite(*maxPitchDegrees) ||
                            *minPitchDegrees < 0 || *maxPitchDegrees > 90 || *minPitchDegrees > *maxPitchDegrees))) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        if (pitchAnimation) {
            pitchAnimation->cancel();
            pitchAnimation = nullptr;
        }
    }
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        this->minPitchDegrees = minPitchDegrees;
        this->maxPitchDegrees = maxPitchDegrees;
        cameraPitch = getCameraPitch();
        validVpMatrix = false;
    }
    notifyListeners(ListenerType::BOUNDS);
    mapInterface->invalidate();
}

std::optional<float> MapCamera3d::getMinPitch() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    return minPitchDegrees;
}

std::optional<float> MapCamera3d::getMaxPitch() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    return maxPitchDegrees;
}

float MapCamera3d::getPitch() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    return static_cast<float>(cameraPitch);
}

void MapCamera3d::setPitch(float pitchDegrees) {
    if (!std::isfinite(pitchDegrees) || cameraFrozen || cameraMode == MapCamera3dMode::POSE || customViewMatrixEnabled) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        if (pitchAnimation) {
            pitchAnimation->cancel();
            pitchAnimation = nullptr;
        }
    }
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        // Keep the requested pitch constant across zoom changes without reapplying
        // the camera config's potentially stale zoom limits.
        cameraZoomConfig.pitchInterpolationValues = CameraInterpolation({{0.0f, pitchDegrees}});
        const auto targetPitch = getCameraPitch();
        if (targetPitch == cameraPitch) {
            return;
        }
        const auto viewport = mapInterface->getRenderingContext()->getViewportSize();
        const Vec2F screenCenter(viewport.x * 0.5f, viewport.y * 0.5f);
        std::optional<Coord> anchor;
        if (viewport.x > 0 && viewport.y > 0) {
            updateMatrices();
            const auto hit = gestureAnchorFromScreenPosition(screenCenter);
            if (hit.systemIdentifier != -1 && std::isfinite(hit.x) && std::isfinite(hit.y) && std::isfinite(hit.z)) {
                anchor = hit;
            }
        }
        cameraPitch = targetPitch;
        validVpMatrix = false;
        if (anchor) {
            updateMatrices();
            anchorGestureAtScreenPosition(*anchor, screenCenter);
            const auto [position, correctedZoom] = getBoundsCorrectedCoords(focusPointPosition, zoom);
            focusPointPosition = position;
            updateZoom(correctedZoom);
            updateMatrices();
        }
        if (lastTwoFingerScreenCenter && viewport.x > 0 && viewport.y > 0) {
            // A combined pinch must continue from the surface now under its midpoint,
            // not undo the screen-centered tilt by restoring its pre-tilt anchor.
            updateMatrices();
            lastOnTouchDownCoord = gestureAnchorFromScreenPosition(*lastTwoFingerScreenCenter);
        }
    }
    notifyListeners(ListenerType::BOUNDS);
    mapInterface->invalidate();
}

void MapCamera3d::setCameraConfig(const Camera3dConfig &config, std::optional<float> durationSeconds,
                                  std::optional<float> targetZoom, const std::optional<::Coord> &targetCoordinate) {
    {
        std::lock_guard<std::recursive_mutex> lock(animationMutex);
        if (pitchAnimation) {
            pitchAnimation->cancel();
            pitchAnimation = nullptr;
        }
        if (verticalDisplacementAnimation) {
            verticalDisplacementAnimation->cancel();
            verticalDisplacementAnimation = nullptr;
        }
        if (targetZoom && zoomAnimation) {
            zoomAnimation->cancel();
            zoomAnimation = nullptr;
        }
        if (targetCoordinate && coordAnimation) {
            coordAnimation->cancel();
            coordAnimation = nullptr;
        }
    }

    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        cameraZoomConfig = config;
        if (!config.allowUserInteraction) inertia = std::nullopt;
    }

    double initialZoom = zoom;

    zoomMin = cameraZoomConfig.minZoom;
    zoomMax = cameraZoomConfig.maxZoom;

    if (targetZoom) {
        // temporarily set target zoom to get target pitch
        this->zoom = *targetZoom;
    }

    double targetPitch = getCameraPitch();
    double targetVerticalDisplacement = getCameraVerticalDisplacement();
    this->zoom = initialZoom;


    auto mapInterface = this->mapInterface;
    auto renderingContext = mapInterface ? mapInterface->getRenderingContext() : nullptr;

    if (!renderingContext){
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        this->cameraPitch = targetPitch;
        this->cameraVerticalDisplacement = targetVerticalDisplacement;
        if (targetZoom) {
            this->zoom = *targetZoom;
        }
        if (targetCoordinate) {
            this->focusPointPosition = *targetCoordinate;
        }
        return;
    }

    auto viewPortSize = renderingContext->getViewportSize();

    if (durationSeconds && viewPortSize.x > 0 && viewPortSize.y > 0) {
        int64_t duration = *durationSeconds * 1000;
        double initialPitch = cameraPitch;
        double initialVerticalDisplacement = cameraVerticalDisplacement;

        std::weak_ptr<MapCamera3d> weakSelf = std::static_pointer_cast<MapCamera3d>(shared_from_this());

        std::lock_guard<std::recursive_mutex> lock(animationMutex);

        pitchAnimation = std::make_shared<DoubleAnimation>(
            duration, initialPitch, targetPitch, InterpolatorFunction::EaseInOut,
            [weakSelf](double pitch) {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->cameraPitch = pitch;
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                }
            },
            [weakSelf, targetPitch] {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->cameraPitch = targetPitch;
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    selfPtr->pitchAnimation = nullptr;
                }
            });
        pitchAnimation->start();

        verticalDisplacementAnimation = std::make_shared<DoubleAnimation>(
            duration, initialVerticalDisplacement, targetVerticalDisplacement, InterpolatorFunction::EaseInOut,
            [weakSelf](double dis) {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->cameraVerticalDisplacement = dis;
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    auto mapInterface = selfPtr->mapInterface;
                    if (mapInterface) {
                        mapInterface->invalidate();
                    }
                }
            },
            [weakSelf, targetVerticalDisplacement] {
                if (auto selfPtr = weakSelf.lock()) {
                    selfPtr->cameraVerticalDisplacement = targetVerticalDisplacement;
                    selfPtr->notifyListeners(ListenerType::BOUNDS);
                    selfPtr->verticalDisplacementAnimation = nullptr;
                }
            });
        verticalDisplacementAnimation->start();

        if (targetZoom) {
            zoomAnimation = std::make_shared<DoubleAnimation>(
                duration, initialZoom, *targetZoom, InterpolatorFunction::EaseInOut,
                [weakSelf](double zoom) {
                    if (auto selfPtr = weakSelf.lock()) {
                        selfPtr->zoom = zoom;
                        selfPtr->notifyListeners(ListenerType::BOUNDS);
                        auto mapInterface = selfPtr->mapInterface;
                        if (mapInterface) {
                            mapInterface->invalidate();
                        }
                    }
                },
                [weakSelf, targetZoom] {
                    if (auto selfPtr = weakSelf.lock()) {
                        selfPtr->zoom = *targetZoom;
                        selfPtr->notifyListeners(ListenerType::BOUNDS);
                        selfPtr->zoomAnimation = nullptr;
                    }
                });
            zoomAnimation->start();
        }

        if (targetCoordinate) {
            Coord startPosition = conversionHelper->convert(CoordinateSystemIdentifiers::EPSG4326(), focusPointPosition);

            coordAnimation = std::make_shared<CoordAnimation>(
                duration, startPosition, *targetCoordinate, std::nullopt, InterpolatorFunction::EaseInOut,
                [weakSelf](Coord positionMapSystem) {
                    if (auto selfPtr = weakSelf.lock()) {
                        assert(positionMapSystem.systemIdentifier == 4326);
                        std::lock_guard<std::recursive_mutex> lock(selfPtr->paramMutex);
                        selfPtr->focusPointPosition = positionMapSystem;
                        selfPtr->notifyListeners(ListenerType::BOUNDS);
                        auto mapInterface = selfPtr->mapInterface;
                        if (mapInterface) {
                            mapInterface->invalidate();
                        }
                    }
                },
                [weakSelf] {
                    if (auto selfPtr = weakSelf.lock()) {
                        assert(selfPtr->coordAnimation->endValue.systemIdentifier == 4326);
                        std::lock_guard<std::recursive_mutex> lock(selfPtr->paramMutex);
                        selfPtr->focusPointPosition = selfPtr->coordAnimation->endValue;
                        selfPtr->notifyListeners(ListenerType::BOUNDS);
                        selfPtr->coordAnimation = nullptr;
                        auto mapInterface = selfPtr->mapInterface;
                        if (mapInterface) {
                            mapInterface->invalidate();
                        }
                    }
                });
            coordAnimation->start();
        }
    } else {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        this->cameraPitch = targetPitch;
        this->cameraVerticalDisplacement = targetVerticalDisplacement;
        if (targetZoom) {
            this->zoom = *targetZoom;
        }
        if (targetCoordinate) {
            this->focusPointPosition = *targetCoordinate;
        }
    }

    // A synchronous configuration change must reach tile selection with the
    // same matrices that the next frame renders. Merely invalidating the map
    // leaves listeners with the previous view until another camera gesture.
    if (!durationSeconds || viewPortSize.x <= 0 || viewPortSize.y <= 0) {
        {
            std::lock_guard<std::recursive_mutex> lock(paramMutex);
            validVpMatrix = false;
        }
        notifyListeners(ListenerType::BOUNDS);
    }
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

Camera3dConfig MapCamera3d::getCameraConfig() { return cameraZoomConfig; }

void MapCamera3d::setCustomViewMatrix(const std::vector<float> &viewMatrix) {
    if (viewMatrix.size() != 16) {
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        customViewMatrixEnabled = true;
        customViewMatrix.assign(viewMatrix.begin(), viewMatrix.end());
        validVpMatrix = false;
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void MapCamera3d::clearCustomViewMatrix() {
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        customViewMatrixEnabled = false;
        validVpMatrix = false;
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void MapCamera3d::setCustomProjectionMatrix(const std::vector<float> &projectionMatrix) {
    if (projectionMatrix.size() != 16) {
        return;
    }

    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        customProjectionMatrixEnabled = true;
        customProjectionMatrixIsPoseScoped = false;
        customProjectionMatrix.assign(projectionMatrix.begin(), projectionMatrix.end());
        validVpMatrix = false;
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

void MapCamera3d::clearCustomProjectionMatrix() {
    {
        std::lock_guard<std::recursive_mutex> lock(paramMutex);
        customProjectionMatrixEnabled = false;
        customProjectionMatrixIsPoseScoped = false;
        validVpMatrix = false;
    }

    notifyListeners(ListenerType::BOUNDS | ListenerType::MAP_INTERACTION);
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}

std::shared_ptr<MapCameraInterface> MapCamera3d::asMapCameraInterface() { return shared_from_this(); }

void MapCamera3d::notifyListenerBoundsChange() { notifyListeners(ListenerType::BOUNDS); }

double MapCamera3d::clampedOrbitZoom(double value) {
    return std::clamp(value, getMaxZoom(), getMinZoom());
}

double MapCamera3d::clampedOrbitPitch(double value) {
    return minPitchDegrees && maxPitchDegrees ? std::clamp(value, double(*minPitchDegrees), double(*maxPitchDegrees)) : value;
}

void MapCamera3d::updateZoom(double zoom_) {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    zoom = clampedOrbitZoom(zoom_);
    cameraVerticalDisplacement = getCameraVerticalDisplacement();
    cameraPitch = getCameraPitch();
}

double MapCamera3d::getCameraVerticalDisplacement() {
    return valueForZoom(cameraZoomConfig.verticalDisplacementInterpolationValues, zoom);
}

double MapCamera3d::getCameraPitch() {
    const double pitch = valueForZoom(cameraZoomConfig.pitchInterpolationValues, zoom);
    return clampedOrbitPitch(pitch);
}

double MapCamera3d::getCameraFieldOfView() {
    std::lock_guard<std::recursive_mutex> lock(paramMutex);
    if (orbitVerticalFieldOfView) {
        const auto size = mapInterface->getRenderingContext()->getViewportSize();
        const double aspect = double(std::max(1, size.x)) / std::max(1, size.y);
        return 2.0 * std::atan(std::tan(*orbitVerticalFieldOfView * M_PI / 360.0) * aspect) * 180.0 / M_PI;
    }
    return MapCameraOrbitMath::fieldOfViewDegrees;
}

double MapCamera3d::getCameraDistance(Vec2I sizeViewport, double zoom) {
    const float d = MapCameraOrbitMath::distanceForZoom(zoom, sizeViewport.x, screenDensityPpi, getCameraFieldOfView());
    float R = 6378137.0;
    return d / R;
}

double MapCamera3d::zoomForMeterWidth(Vec2I sizeViewport, Vec2F sizeMeters) {
    double pixelsPerMeter = this->screenDensityPpi / 0.0254;
    double vpr = (double)sizeViewport.x / (double)sizeViewport.y;
    if (vpr < 1) {
        vpr = 1.0 / vpr;
    }

    double fx = getCameraFieldOfView();
    double halfAngleRadianX = fx * 0.5 * M_PI / 180.0;
    double fy = 2 * atan(vpr * tan(halfAngleRadianX));
    double halfAngleRadianY = fy * 0.5 * M_PI / 180.0;

    double metersX = sizeMeters.x * 0.5 * vpr;
    double metersY = sizeMeters.y * 0.5 * vpr;
    double wX = sizeViewport.x;
    double wY = sizeViewport.y;

    double dx = metersX / tan(halfAngleRadianX);
    double zoomX = 2.0 * dx * pixelsPerMeter * std::tan(halfAngleRadianX) / wX;
    double dy = metersY / tan(halfAngleRadianY);
    double zoomY = 2.0 * dy * pixelsPerMeter * std::tan(halfAngleRadianY) / wY;

    return std::max(zoomX, zoomY);
}

float MapCamera3d::valueForZoom(const CameraInterpolation &interpolator, double zoom) {
    if (interpolator.stops.size() == 0) {
        return 0;
    }

    // 0 --> minZoom
    // 1 --> maxZoom
    auto t = zoomMax != zoomMin ? (zoomMin - zoom) / (zoomMin - zoomMax) : 0.0;
    const auto &values = interpolator.stops;

    if (t <= values.front().stop) {
        return values.front().value;
    }

    if (t >= values.back().stop) {
        return values.back().value;
    }

    // Find the correct segment where t lies
    for (size_t i = 1; i < values.size(); ++i) {
        if (t <= values[i].stop) {
            const auto &a = values[i - 1];
            const auto &b = values[i];

            // Linear interpolation
            float interp = (t - a.stop) / (b.stop - a.stop);
            return a.value + interp * (b.value - a.value);
        }
    }
#if __cplusplus >= 202302L
    std::unreachable();
#else
    __builtin_unreachable();
#endif
}

// Convert degrees to radians
double toRadians(double degrees) { return degrees * M_PI / 180.0; }

// Haversine formula to calculate distance between two lat/lon points
double MapCamera3d::haversineDistance(double lat1, double lon1, double lat2, double lon2) {
    double lat1Rad = lat1 * M_PI / 180.0;
    double lon1Rad = lon1 * M_PI / 180.0;
    double lat2Rad = lat2 * M_PI / 180.0;
    double lon2Rad = lon2 * M_PI / 180.0;

    double deltaLat = lat2Rad - lat1Rad;
    double deltaLon = lon2Rad - lon1Rad;

    double a = std::sin(deltaLat / 2) * std::sin(deltaLat / 2) +
               std::cos(lat1Rad) * std::cos(lat2Rad) * std::sin(deltaLon / 2) * std::sin(deltaLon / 2);

    double c = 2 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
    return 6378137.0 * c;
}

// Calculate the maximum distance for the bounding box
Vec2F MapCamera3d::calculateDistance(double latTopLeft, double lonTopLeft, double latBottomRight, double lonBottomRight) {
    // Width distance (horizontal distance)
    double width = haversineDistance(latTopLeft, lonTopLeft, latTopLeft, lonBottomRight);

    // Height distance (vertical distance)
    double height = haversineDistance(latTopLeft, lonTopLeft, latBottomRight, lonTopLeft);

    // Return the maximum of the two distances
    return Vec2F(width, height);
}
