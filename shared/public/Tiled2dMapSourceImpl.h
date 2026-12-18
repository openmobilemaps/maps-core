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

#include "Logger.h"
#include "CoordinatesUtil.h"
#include "DateHelper.h"
#include "HashedTuple.h"
#include "DisplacedTerrainTiled2dMap3dTileSelection.h"
#include "TileCacheMemoryState.h"
#include "Tiled2dMapSource.h"
#include "TileMaskRects.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "TiledLayerError.h"

#include "Matrix.h"
#include "PolygonCoord.h"
#include "TrigonometryLUT.h"
#include "Vec3DHelper.h"
#include "gpc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>

static bool forceDrawPreviousLayersForConfig(const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig) {
    auto vectorLayerConfig = std::dynamic_pointer_cast<Tiled2dMapVectorLayerConfig>(layerConfig);
    return vectorLayerConfig && vectorLayerConfig->getForceDrawPreviousLayers();
}

static bool precisionMetricAffectsVisibleTileHash(const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                                  bool forceDrawPreviousLayers) {
    if (!forceDrawPreviousLayers) {
        return false;
    }

    auto vectorLayerConfig = std::dynamic_pointer_cast<Tiled2dMapVectorLayerConfig>(layerConfig);
    return vectorLayerConfig && vectorLayerConfig->getCrossfadeDrawPreviousLayers();
}

template <class L, class R>
Tiled2dMapSource<L, R>::Tiled2dMapSource(const MapConfig &mapConfig, const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                         const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                                         const std::shared_ptr<SchedulerInterface> &scheduler, float screenDensityPpi,
                                         size_t loaderCount, std::string layerName)
    : mapConfig(mapConfig)
    , layerConfig(layerConfig)
    , conversionHelper(conversionHelper)
    , scheduler(scheduler)
    , zoomLevelInfos(layerConfig->getZoomLevelInfos())
    , zoomInfo(layerConfig->getZoomInfo())
    , forceDrawPreviousLayers(forceDrawPreviousLayersForConfig(layerConfig))
    , layerSystemId(layerConfig->getCoordinateSystemIdentifier())
    , isPaused(false)
    , screenDensityPpi(screenDensityPpi)
    , layerName(layerName)
    , curT(std::numeric_limits<decltype(curT)>::lowest())
    , curZoom(std::numeric_limits<decltype(curZoom)>::lowest())
    , loadingQueues(loaderCount)
    , tileSelection(makeDefaultTiled2dMap3dTileSelection<Tiled2dMapSource<L, R>>()) {
    std::sort(zoomLevelInfos.begin(), zoomLevelInfos.end(),
              [](const Tiled2dMapZoomLevelInfo &a, const Tiled2dMapZoomLevelInfo &b) -> bool { return a.zoom > b.zoom; });
    topMostZoomLevel = zoomLevelInfos.empty() ? 0 : zoomLevelInfos.begin()->zoomLevelIdentifier;

    // add virtual zoom levels and sort again
    auto virtualZoomLevelInfos = layerConfig->getVirtualZoomLevelInfos();
    zoomLevelInfosWithVirtual.insert(zoomLevelInfosWithVirtual.end(), zoomLevelInfos.begin(), zoomLevelInfos.end());
    zoomLevelInfosWithVirtual.insert(zoomLevelInfosWithVirtual.end(), virtualZoomLevelInfos.begin(), virtualZoomLevelInfos.end());
    std::sort(zoomLevelInfosWithVirtual.begin(), zoomLevelInfosWithVirtual.end(),
              [](const Tiled2dMapZoomLevelInfo &a, const Tiled2dMapZoomLevelInfo &b) -> bool { return a.zoom > b.zoom; });
    initializeZoomLevelGeometryWithVirtual();
}

template <class L, class R> void Tiled2dMapSource<L, R>::initializeZoomLevelGeometryWithVirtual() {
    zoomLevelGeometryWithVirtual.clear();
    zoomLevelGeometryWithVirtual.reserve(zoomLevelInfosWithVirtual.size());

    for (const auto &level : zoomLevelInfosWithVirtual) {
        const double boundsRatio = std::abs(((level.bounds.bottomRight.y - level.bounds.topLeft.y) / level.numTilesY) /
                                            ((level.bounds.bottomRight.x - level.bounds.topLeft.x) / level.numTilesX));
        const double tileWidth = level.tileWidthLayerSystemUnits;
        const double tileHeight = tileWidth * boundsRatio;

        RectCoord layerBounds = conversionHelper->convertRect(layerSystemId, level.bounds);
        const bool leftToRight = layerBounds.topLeft.x < layerBounds.bottomRight.x;
        const bool topToBottom = layerBounds.topLeft.y < layerBounds.bottomRight.y;
        const double tileWidthAdj = leftToRight ? tileWidth : -tileWidth;
        const double tileHeightAdj = topToBottom ? tileHeight : -tileHeight;

        zoomLevelGeometryWithVirtual.push_back({tileWidthAdj, tileHeightAdj, layerBounds.topLeft.x, layerBounds.topLeft.y});
    }
}

const static double VIEWBOUNDS_PADDING_MIN_DIM_PC = 0.15;
const static int8_t ALWAYS_KEEP_LEVEL_TARGET_ZOOM_OFFSET = -8;

static int effectiveNumDrawPreviousLayers(const Tiled2dMapZoomInfo &zoomInfo, bool forceDrawPreviousLayers) {
    return forceDrawPreviousLayers ? std::max(1, zoomInfo.numDrawPreviousLayers) : zoomInfo.numDrawPreviousLayers;
}

static std::optional<int> zoomLevelIndexForIdentifier(const std::vector<Tiled2dMapZoomLevelInfo> &zoomLevelInfos,
                                                      int32_t zoomIdentifier) {
    for (int index = 0; index < zoomLevelInfos.size(); ++index) {
        if (zoomLevelInfos[index].zoomLevelIdentifier == zoomIdentifier) {
            return index;
        }
    }
    return std::nullopt;
}

[[maybe_unused]] static bool isForcedPreviousLayer(const std::vector<Tiled2dMapZoomLevelInfo> &zoomLevelInfos,
                                                   const Tiled2dMapZoomInfo &zoomInfo,
                                                   bool forceDrawPreviousLayers,
                                                   int32_t currentZoomLevelIdentifier,
                                                   int32_t tileZoomLevelIdentifier) {
    if (!forceDrawPreviousLayers || tileZoomLevelIdentifier == currentZoomLevelIdentifier) {
        return false;
    }

    const auto currentZoomLevelIndex = zoomLevelIndexForIdentifier(zoomLevelInfos, currentZoomLevelIdentifier);
    const auto tileZoomLevelIndex = zoomLevelIndexForIdentifier(zoomLevelInfos, tileZoomLevelIdentifier);
    if (!currentZoomLevelIndex || !tileZoomLevelIndex || *tileZoomLevelIndex >= *currentZoomLevelIndex) {
        return false;
    }

    const int numPreviousLayers = effectiveNumDrawPreviousLayers(zoomInfo, forceDrawPreviousLayers);
    return (*currentZoomLevelIndex - *tileZoomLevelIndex) <= numPreviousLayers;
}

template <class L, class R> bool Tiled2dMapSource<L, R>::isTileVisible(const Tiled2dMapTileInfo &tileInfo) {
    return currentVisibleTiles.count(tileInfo) > 0;
}

template <class L, class R> void Tiled2dMapSource<L, R>::setMaskTileGeometryTileSelectionOptimizationEnabled(bool enabled) {
    if (maskTileGeometryTileSelectionOptimizationEnabled == enabled) {
        return;
    }

    maskTileGeometryTileSelectionOptimizationEnabled = enabled;
    lastVisibleTilesHash = -1;
    lastCameraInputHash = -1;
}

template <class L, class R> void Tiled2dMapSource<L, R>::setDisplacedTerrainTileSelectionEnabled(bool enabled) {
    if (displacedTerrainTileSelectionEnabled == enabled) {
        return;
    }

    displacedTerrainTileSelectionEnabled = enabled;
    update3dTileSelection();
}

template <class L, class R> void Tiled2dMapSource<L, R>::update3dTileSelection() {
    tileSelection = (displacedTerrainTileSelectionEnabled || poseCameraActive)
                        ? makeDisplacedTerrainTiled2dMap3dTileSelection<Tiled2dMapSource<L, R>>()
                        : makeDefaultTiled2dMap3dTileSelection<Tiled2dMapSource<L, R>>();
    lastVisibleTilesHash = -1;
    lastCameraInputHash = -1;
}

static double precisionStartMetricForZoomLevelPair(const Tiled2dMapZoomLevelInfo &previousZoomLevelInfo,
                                                   const Tiled2dMapZoomLevelInfo &currentZoomLevelInfo) {
    if (previousZoomLevelInfo.numTilesX > 0 &&
        previousZoomLevelInfo.numTilesY > 0 &&
        currentZoomLevelInfo.numTilesX > previousZoomLevelInfo.numTilesX &&
        currentZoomLevelInfo.numTilesY > previousZoomLevelInfo.numTilesY) {
        const double scaleX = currentZoomLevelInfo.numTilesX / static_cast<double>(previousZoomLevelInfo.numTilesX);
        const double scaleY = currentZoomLevelInfo.numTilesY / static_cast<double>(previousZoomLevelInfo.numTilesY);
        return 1.0 / std::max(scaleX, scaleY);
    }

    const int zoomDelta = currentZoomLevelInfo.zoomLevelIdentifier - previousZoomLevelInfo.zoomLevelIdentifier;
    if (zoomDelta > 0 && zoomDelta <= 16) {
        return 1.0 / static_cast<double>(1 << zoomDelta);
    }

    return 0.5;
}

template <class L, class R>
double Tiled2dMapSource<L, R>::precisionMetricForZoomInterval(const Tiled2dMapZoomLevelInfo &previousLevel,
                                                              const Tiled2dMapZoomLevelInfo &currentLevel,
                                                              double startZoom, double endZoom, double normalizedZoom) {
    if (startZoom <= endZoom || !std::isfinite(normalizedZoom)) {
        return 1.0;
    }
    const double progress = std::clamp((startZoom - normalizedZoom) / (startZoom - endZoom), 0.0, 1.0);
    const double startMetric = precisionStartMetricForZoomLevelPair(previousLevel, currentLevel);
    return startMetric + progress * (1.0 - startMetric);
}

template <class L, class R>
double Tiled2dMapSource<L, R>::precisionMetricFor2dZoomLevel(const std::vector<Tiled2dMapZoomLevelInfo> &zoomLevelInfos,
                                                             int zoomLevelIndex, double normalizedZoom) {
    if (zoomLevelIndex <= 0 || zoomLevelIndex >= zoomLevelInfos.size()) {
        return 1.0;
    }

    const auto &currentZoomLevelInfo = zoomLevelInfos[zoomLevelIndex];
    const auto &previousZoomLevelInfo = zoomLevelInfos[zoomLevelIndex - 1];
    const double zoomRange = zoomLevelIndex + 1 < zoomLevelInfos.size()
        ? currentZoomLevelInfo.zoom - zoomLevelInfos[zoomLevelIndex + 1].zoom
        : previousZoomLevelInfo.zoom - currentZoomLevelInfo.zoom;
    if (!std::isfinite(normalizedZoom) || zoomRange == 0.0) {
        return 1.0;
    }

    const double startPrecisionMetric = precisionStartMetricForZoomLevelPair(previousZoomLevelInfo, currentZoomLevelInfo);
    if (normalizedZoom > currentZoomLevelInfo.zoom) {
        const double previousLevelRange = previousZoomLevelInfo.zoom - currentZoomLevelInfo.zoom;
        if (previousLevelRange != 0.0) {
            const double previousLevelProgress = std::clamp((previousZoomLevelInfo.zoom - normalizedZoom) / previousLevelRange, 0.0, 1.0);
            return startPrecisionMetric + previousLevelProgress * (1.0 - startPrecisionMetric);
        }
    }

    const double currentLevelProgress = std::clamp((currentZoomLevelInfo.zoom - normalizedZoom) / zoomRange, 0.0, 1.0);
    return startPrecisionMetric + currentLevelProgress * (1.0 - startPrecisionMetric);
}

template <class L, class R>
::Vec3D Tiled2dMapSource<L, R>::transformToView(const ::Coord &position, const std::vector<float> &viewMatrix,
                                                const Vec3D &origin) {

    const auto &mapCoord = conversionHelper->convertToRenderSystem(position);

    const double rx = origin.x;
    const double ry = origin.y;
    const double rz = origin.z;

    double sinX, cosX, sinY, cosY;
    lut::sincos(mapCoord.y, sinY, cosY);
    lut::sincos(mapCoord.x, sinX, cosX);

    static thread_local std::vector<float> inVec(4);
    static thread_local std::vector<float> outVec(4);

    inVec[0] = (float)((mapCoord.z * sinY * cosX - rx));
    inVec[1] = (float)((mapCoord.z * cosY - ry));
    inVec[2] = (float)((-mapCoord.z * sinY * sinX - rz));
    inVec[3] = 1.0f;

    Matrix::multiply(viewMatrix, inVec, outVec);

    return Vec3D(outVec[0] / outVec[3], outVec[1] / outVec[3], outVec[2] / outVec[3]);
}

template <class L, class R>
::Vec3D Tiled2dMapSource<L, R>::projectToScreen(const ::Vec3D &position, const std::vector<float> &projectionMatrix) {
    static thread_local std::vector<float> inVec(4);
    static thread_local std::vector<float> outVec(4);

    inVec[0] = (float)position.x;
    inVec[1] = (float)position.y;
    inVec[2] = (float)position.z;
    inVec[3] = 1.0f;

    Matrix::multiply(projectionMatrix, inVec, outVec);

    return Vec3D(outVec[0] / outVec[3], outVec[1] / outVec[3], outVec[2] / outVec[3]);
}

template <class L, class R>
void Tiled2dMapSource<L, R>::onCameraChange(const std::vector<float> &viewMatrix, const std::vector<float> &projectionMatrix,
                                            const ::Vec3D &origin, float verticalFov, float horizontalFov, float width,
                                            float height, float focusPointAltitude, const ::Coord &focusPointPosition, float zoom,
                                            const std::optional<::Vec3D> &cameraPosition, ::MapCamera3dMode cameraMode) {
    if (!isLayerAttached) return;

    const bool nextPoseCameraActive = cameraMode == MapCamera3dMode::POSE && cameraPosition.has_value();
    if (poseCameraActive != nextPoseCameraActive) {
        poseCameraActive = nextPoseCameraActive;
        update3dTileSelection();
    }
    if (!isPaused && !isTileLoadingPaused && width > 0 && height > 0) {
        receivedVisibleBounds = true;
    }
    applyPoseTileCacheTrim();
    lastCameraInput = CameraInput{viewMatrix, projectionMatrix, origin, verticalFov, horizontalFov, width, height,
                                  focusPointAltitude, focusPointPosition, zoom, cameraPosition, cameraMode};
    // Pose cameras live on the unit sphere: moving the eye about 100 m restarts the surround refinement,
    // turning keeps it.
    if (nextPoseCameraActive) {
        constexpr double resetDistance = 100.0 / 6378137.0;
        const ::Vec3D eye = *cameraPosition + origin;
        if (!poseSurroundRefinementEye || std::hypot(eye.x - poseSurroundRefinementEye->x, eye.y - poseSurroundRefinementEye->y,
                                                     eye.z - poseSurroundRefinementEye->z) > resetDistance) {
            poseSurroundRefinementEye = eye;
            poseSurroundRefinement = 0;
        }
    } else {
        poseSurroundRefinementEye = std::nullopt;
        poseSurroundRefinement = 0;
    }
    get3dTileSelection().onCameraChange(*this, viewMatrix, projectionMatrix, origin, verticalFov, horizontalFov, width, height,
                                        focusPointAltitude, focusPointPosition, zoom, cameraPosition, cameraMode);
}

template <class L, class R>
void Tiled2dMapSource<L, R>::onVisibleBoundsChanged(const ::RectCoord &visibleBounds, int curT_, double zoom) {
    if (!isLayerAttached || isPaused || isTileLoadingPaused) {
        return;
    }
    RectCoord visibleBoundsLayer = conversionHelper->convertRect(layerSystemId, visibleBounds);
    double visibleWidth = visibleBoundsLayer.bottomRight.x - visibleBoundsLayer.topLeft.x;
    double visibleHeight = visibleBoundsLayer.topLeft.y - visibleBoundsLayer.bottomRight.y;
    // Globe cameras can supply an empty placeholder before their 3D tile update.
    if (!std::isfinite(visibleWidth) || !std::isfinite(visibleHeight) || visibleWidth == 0 || visibleHeight == 0) {
        return;
    }
    receivedVisibleBounds = true;

    if (((currentViewBoundsRect && visibleBoundsLayer != *currentViewBoundsRect) || curT != curT_)) {
        for (auto it = currentlyLoading.begin(); it != currentlyLoading.end();) {
            if (it->first.t != curT_) {
                cancelLoad(it->first, it->second.loaderIndex);
                it = currentlyLoading.erase(it);
            } else
                it++;
        }
    }
    curT = curT_;
    curZoom = zoom;

    const auto dataBounds = layerConfig->getBounds();

    double centerVisibleX = visibleBoundsLayer.topLeft.x + 0.5 * (visibleBoundsLayer.bottomRight.x - visibleBoundsLayer.topLeft.x);
    double centerVisibleY = visibleBoundsLayer.topLeft.y + 0.5 * (visibleBoundsLayer.bottomRight.y - visibleBoundsLayer.topLeft.y);

    size_t numZoomLevels = zoomLevelInfos.size();
    int targetZoomLayer = -1;

    const auto zoomScale = tileZoomScaleFactor();
    const double normalizedZoom = zoom / zoomScale;
    const bool includePrecisionMetricInVisibleTileHash =
        precisionMetricAffectsVisibleTileHash(layerConfig, forceDrawPreviousLayers);

    if (!zoomInfo.underzoom &&
        (zoomLevelInfos.empty() || zoomLevelInfos[0].zoom * zoomScale < zoom) &&
        (zoomLevelInfos.empty() ||
         zoomLevelInfos[0].zoomLevelIdentifier != 0)) { // enable underzoom if the first zoomLevel is zoomLevelIdentifier == 0
        if (lastVisibleTilesHash != 0) {
            lastVisibleTilesHash = 0;
            onVisibleTilesChanged({}, false);
        }
        return;
    }

    for (int i = 0; i < numZoomLevels; i++) {
        const Tiled2dMapZoomLevelInfo &zoomLevelInfo = zoomLevelInfos.at(i);
        if (zoomScale * zoomLevelInfo.zoom < zoom) {
            targetZoomLayer = std::max(i - 1, 0);
            break;
        }
    }
    if (targetZoomLayer < 0) {
        if (!zoomInfo.overzoom) {
            onVisibleTilesChanged({}, false);
            return;
        }
        targetZoomLayer = (int)numZoomLevels - 1;
    }

    int targetZoomLevelIdentifier = zoomLevelInfos.at(targetZoomLayer).zoomLevelIdentifier;
    int startZoomLayer = 0;
    int endZoomLevel = std::min((int)numZoomLevels - 1, targetZoomLayer + 2);
    int keepZoomLevelOffset = std::max(zoomLevelInfos.at(startZoomLayer).zoomLevelIdentifier,
                                       zoomLevelInfos.at(endZoomLevel).zoomLevelIdentifier + ALWAYS_KEEP_LEVEL_TARGET_ZOOM_OFFSET) -
                              targetZoomLevelIdentifier;

    int distanceWeight = 100;
    bool prioritizeTime = true;
    int zoomLevelWeight = (prioritizeTime ? 100000 : 1000) * zoomLevelInfos.at(0).numTilesT;
    int zDistanceWeight = (prioritizeTime ? 1000 : 100000) * zoomLevelInfos.at(0).numTilesT;
    int onScreenWeight = 10000000 * zoomLevelInfos.at(0).numTilesT;

    std::vector<VisibleTilesLayer> layers;

    double viewboundsPadding = VIEWBOUNDS_PADDING_MIN_DIM_PC * std::min(std::abs(visibleWidth), std::abs(visibleHeight));

    double signWidth = visibleWidth / std::abs(visibleWidth);
    const double visibleLeft = visibleBoundsLayer.topLeft.x - signWidth * viewboundsPadding;
    const double visibleRight = visibleBoundsLayer.bottomRight.x + signWidth * viewboundsPadding;
    visibleWidth = std::abs(visibleWidth) + 2 * viewboundsPadding;

    double signHeight = visibleHeight / std::abs(visibleHeight);
    const double visibleTop = visibleBoundsLayer.topLeft.y + signHeight * viewboundsPadding;
    const double visibleBottom = visibleBoundsLayer.bottomRight.y - signHeight * viewboundsPadding;
    visibleHeight = std::abs(visibleHeight) + 2 * viewboundsPadding;

    size_t visibleTileHash = targetZoomLevelIdentifier;

    for (int i = startZoomLayer; i <= endZoomLevel; i++) {
        const Tiled2dMapZoomLevelInfo &zoomLevelInfo = zoomLevelInfos.at(i);
        const double precisionMetric = precisionMetricFor2dZoomLevel(zoomLevelInfos, i, normalizedZoom);

        // If there is only one zoom level (zoomLevel 0), we disregard the min and max zoomLevel settings.
        // This is because a GeoJSON with only points inherently has zoomLevel 0, and restricting the zoom level
        // in such cases wouldn't be meaningful. Therefore, we skip the zoom level checks when startZoomLayer
        // and endZoomLevel are both zero.
        if (!(startZoomLayer == 0 && endZoomLevel == 0)) {
            if (minZoomLevelIdentifier.has_value() && zoomLevelInfo.zoomLevelIdentifier < minZoomLevelIdentifier) {
                continue;
            }
            if (maxZoomLevelIdentifier.has_value() && zoomLevelInfo.zoomLevelIdentifier > maxZoomLevelIdentifier) {
                continue;
            }
        }

        VisibleTilesLayer curLayer(i - targetZoomLayer, curT);

        const double boundsRatio =
            std::abs(((zoomLevelInfo.bounds.bottomRight.y - zoomLevelInfo.bounds.topLeft.y) / zoomLevelInfo.numTilesY) /
                     ((zoomLevelInfo.bounds.bottomRight.x - zoomLevelInfo.bounds.topLeft.x) / zoomLevelInfo.numTilesX));
        const double tileWidth = zoomLevelInfo.tileWidthLayerSystemUnits;
        const double tileHeight = zoomLevelInfo.tileWidthLayerSystemUnits * boundsRatio;

        int zoomDistanceFactor = std::abs(zoomLevelInfo.zoomLevelIdentifier - targetZoomLevelIdentifier);

        RectCoord layerBounds = zoomLevelInfo.bounds;
        layerBounds = conversionHelper->convertRect(layerSystemId, layerBounds);

        const bool leftToRight = layerBounds.topLeft.x < layerBounds.bottomRight.x;
        const bool topToBottom = layerBounds.topLeft.y < layerBounds.bottomRight.y;
        const double tileWidthAdj = leftToRight ? tileWidth : -tileWidth;
        const double tileHeightAdj = (topToBottom ? tileHeight : -tileHeight);

        const double boundsLeft = layerBounds.topLeft.x;
        int startTileLeft =
            std::floor(std::max(leftToRight ? (visibleLeft - boundsLeft) : (boundsLeft - visibleLeft), 0.0) / tileWidth);
        int onScreenStartTileLeft = std::floor(std::max(leftToRight ? visibleLeft : -visibleLeft, 0.0) / tileWidth);
        int maxTileLeft =
            std::floor(std::max(leftToRight ? (visibleRight - boundsLeft) : (boundsLeft - visibleRight), 0.0) / tileWidth);
        int onScreenMaxTileLeft = std::floor(std::max(leftToRight ? visibleRight : -visibleRight, 0.0) / tileWidth);

        const double boundsTop = layerBounds.topLeft.y;
        int startTileTop =
            std::floor(std::max(topToBottom ? (visibleTop - boundsTop) : (boundsTop - visibleTop), 0.0) / tileHeight);
        int onScreenStartTileTop = std::floor(std::max(topToBottom ? visibleTop : -visibleTop, 0.0) / tileHeight);
        int maxTileTop =
            std::floor(std::max(topToBottom ? (visibleBottom - boundsTop) : (boundsTop - visibleBottom), 0.0) / tileHeight);
        int onScreenMaxTileTop = std::floor(std::max(topToBottom ? visibleBottom : -visibleBottom, 0.0) / tileHeight);

        if (dataBounds.has_value()) {
            const auto availableTiles = conversionHelper->convertRect(layerSystemId, *dataBounds);

            const double tLength = tileWidth / 256;
            const double tHeight = tileHeight / 256;
            // const double tWidthAdj = leftToRight ? tLength : -tLength;
            // const double tHeightAdj = topToBottom ? tHeight : -tHeight;
            const double originX = leftToRight ? zoomLevelInfo.bounds.topLeft.x : -zoomLevelInfo.bounds.bottomRight.x;
            const double originY = topToBottom ? zoomLevelInfo.bounds.bottomRight.y : -zoomLevelInfo.bounds.topLeft.y;
            const double minAvailableX = leftToRight ? std::min(availableTiles.topLeft.x, availableTiles.bottomRight.x)
                                                     : -std::max(availableTiles.topLeft.x, availableTiles.bottomRight.x);
            const double minAvailableY = topToBottom ? std::min(availableTiles.topLeft.y, availableTiles.bottomRight.y)
                                                     : -std::max(availableTiles.topLeft.y, availableTiles.bottomRight.y);
            const double maxAvailableX = leftToRight ? std::max(availableTiles.topLeft.x, availableTiles.bottomRight.x)
                                                     : -std::min(availableTiles.topLeft.x, availableTiles.bottomRight.x);
            const double maxAvailableY = topToBottom ? std::max(availableTiles.topLeft.y, availableTiles.bottomRight.y)
                                                     : -std::min(availableTiles.topLeft.y, availableTiles.bottomRight.y);

            int min_left_pixel = floor((minAvailableX - originX) / tLength);
            int min_left = std::max(0, min_left_pixel / 256);

            int max_left_pixel = floor((maxAvailableX - originX) / tLength);
            int max_left = std::min(zoomLevelInfo.numTilesX, max_left_pixel / 256);

            int min_top_pixel = floor((minAvailableY - originY) / tHeight);
            int min_top = std::max(0, min_top_pixel / 256);

            int max_top_pixel = floor((maxAvailableY - originY) / tHeight);
            int max_top = std::min(zoomLevelInfo.numTilesY, max_top_pixel / 256);

            startTileLeft = std::max(min_left, startTileLeft);
            maxTileLeft = std::min(max_left, maxTileLeft);
            startTileTop = std::max(min_top, startTileTop);
            maxTileTop = std::min(max_top, maxTileTop);
        }

        const double maxDisCenterX = visibleWidth * 0.5 + tileWidth;
        const double maxDisCenterY = visibleHeight * 0.5 + tileHeight;
        const double maxDisCenter = std::sqrt(maxDisCenterX * maxDisCenterX + maxDisCenterY * maxDisCenterY);

        std::hash_combine(visibleTileHash, std::hash<int>{}(i));
        std::hash_combine(visibleTileHash, std::hash<int>{}(startTileLeft));
        std::hash_combine(visibleTileHash, std::hash<int>{}(maxTileLeft));
        std::hash_combine(visibleTileHash, std::hash<int>{}(startTileTop));
        std::hash_combine(visibleTileHash, std::hash<int>{}(maxTileTop));
        std::hash_combine(visibleTileHash, std::hash<int>{}(curT));
        if (includePrecisionMetricInVisibleTileHash) {
            std::hash_combine(visibleTileHash, quantizeHashValue(precisionMetric, 10000.0));
        }

        for (int x = startTileLeft; x <= maxTileLeft && x < zoomLevelInfo.numTilesX; x++) {
            for (int y = startTileTop; y <= maxTileTop && y < zoomLevelInfo.numTilesY; y++) {
                for (int t = 0; t < zoomLevelInfo.numTilesT; t++) {

                    if (zoomDistanceFactor > 0 && t != curT) {
                        // only consider tiles of current zoom if t is different
                        continue;
                    }

                    const Coord topLeft = Coord(layerSystemId, x * tileWidthAdj + boundsLeft, y * tileHeightAdj + boundsTop, 0);
                    const Coord bottomRight = Coord(layerSystemId, topLeft.x + tileWidthAdj, topLeft.y + tileHeightAdj, 0);

                    const double tileCenterX = topLeft.x + 0.5f * tileWidthAdj;
                    const double tileCenterY = topLeft.y + 0.5f * tileHeightAdj;
                    const double tileCenterDis =
                        std::sqrt(std::pow(tileCenterX - centerVisibleX, 2.0) + std::pow(tileCenterY - centerVisibleY, 2.0));

                    float distanceFactor = (tileCenterDis / maxDisCenter) * distanceWeight;
                    float onScreenFactor = 0;
                    if (x < onScreenStartTileLeft || x > onScreenMaxTileLeft || y < onScreenStartTileTop ||
                        y > onScreenMaxTileTop) {
                        onScreenFactor = onScreenWeight;
                    }
                    float zoomlevelFactor = zoomDistanceFactor * zoomLevelWeight;
                    float zDistanceFactor = std::abs(t - curT) * zDistanceWeight;

                    const int priority = std::ceil(distanceFactor + onScreenFactor + zoomlevelFactor + zDistanceFactor);

                    const RectCoord rect(topLeft, bottomRight);
                    auto tileInfo = Tiled2dMapTileInfo(rect, x, y, t, zoomLevelInfo.zoomLevelIdentifier, zoomLevelInfo.zoom);
                    tileInfo.precisionMetric = precisionMetric;

                    // Keep tiles the source already knows are absent out of the pyramid entirely,
                    // rather than building them and dropping them again in onVisibleTilesChanged.
                    // That filter still has to exist for absence learned *after* a pyramid was
                    // built, but this is what stops a source whose deep levels only cover one
                    // region from enumerating those levels for the whole viewport.
                    if (isTileKnownUnavailable(tileInfo)) {
                        continue;
                    }

                    curLayer.visibleTiles.insert(PrioritizedTiled2dMapTileInfo(tileInfo, priority));
                }
            }
        }

        if (startTileLeft == maxTileLeft && startTileTop == maxTileTop) {
            if (!layers.empty()) {
                layers.back().isLastSingleCover = false;
            }
            curLayer.isLastSingleCover = true;
        }

        layers.push_back(curLayer);
    }

    currentZoomLevelIdentifier = targetZoomLevelIdentifier;
    currentViewBoundsRect = visibleBoundsLayer;
    currentViewBounds = {PolygonCoord({
        Coord(visibleBoundsLayer.topLeft.systemIdentifier, visibleLeft, visibleTop, 0),
        Coord(visibleBoundsLayer.topLeft.systemIdentifier, visibleRight, visibleTop, 0),
        Coord(visibleBoundsLayer.topLeft.systemIdentifier, visibleRight, visibleBottom, 0),
        Coord(visibleBoundsLayer.topLeft.systemIdentifier, visibleLeft, visibleBottom, 0),
        }, {})};

    if (lastVisibleTilesHash != visibleTileHash) {
        lastVisibleTilesHash = visibleTileHash;
        onVisibleTilesChanged(layers, false, keepZoomLevelOffset);
    }
}


template <class L, class R>
void Tiled2dMapSource<L, R>::setTileAvailabilityProvider(
    std::function<std::optional<bool>(const Tiled2dMapTileInfo &)> provider) {
    tileAvailabilityProvider = std::move(provider);
    lastCameraInputHash = size_t(-1);
    lastVisibleTilesHash = size_t(-1);
}

template <class L, class R>
void Tiled2dMapSource<L, R>::setTileAvailability(const std::shared_ptr<::TavIndexInterface> &availability) {
    if (!availability) {
        setTileAvailabilityProvider(nullptr);
        return;
    }
    // The file's tile scheme has to be the one this layer uses, or its x/y/zoom refer to different
    // ground and every answer would be wrong in a way nothing downstream could notice.
    const int32_t layerCrs = layerConfig->getCoordinateSystemIdentifier();
    if (availability->crs() != layerCrs) {
        LogError << "Ignoring the tile availability index for " << layerConfig->getLayerName() << ": it describes crs "
                 << availability->crs() << ", the layer uses " <<= layerCrs;
        return;
    }
    setTileAvailabilityProvider([availability](const Tiled2dMapTileInfo &tile) -> std::optional<bool> {
        return availability->isAvailable(tile.x, tile.y, tile.zoomIdentifier);
    });
}

template <class L, class R> bool Tiled2dMapSource<L, R>::isTileKnownUnavailable(const Tiled2dMapTileInfo &tile) const {
    // Called for every tile of every selection pass, so a source that declares nothing must not
    // pay more than one branch.
    if (tileAvailabilityProvider) {
        const auto available = tileAvailabilityProvider(tile);
        // nullopt: the provider cannot answer yet, so fall back to requesting the tile.
        return available.has_value() && !*available;
    }
    return false;
}

template <class L, class R>
std::unordered_set<Tiled2dMapTileInfo>
Tiled2dMapSource<L, R>::computeAvailabilityPromotions(const std::vector<VisibleTilesLayer> &pyramid) const {
    std::unordered_set<Tiled2dMapTileInfo> promoted;
    // Terrain pose leaves load without parent fallbacks, so a leaf that turned out missing needs
    // its parent promoted even when the source declares no availability.
    const bool promotesNotFound = usesPoseTileCache() && !notFoundTiles.empty();
    if (!tileAvailabilityProvider && !promotesNotFound) {
        return promoted;
    }

    // A coarser tile stands in for the target level exactly where it is the deepest thing that
    // exists: it is available, and the tile one level down covering the same ground is not. That is
    // decidable from the tile itself, so nothing has to be remembered about which tiles the
    // selection walk dropped.
    for (const auto &layer : pyramid) {
        if (layer.targetZoomLevelOffset >= 0) {
            continue;
        }
        for (const auto &tile : layer.visibleTiles) {
            const auto &b = tile.tileInfo.bounds;
            const int32_t system = b.topLeft.systemIdentifier;
            const double xm = 0.5 * (b.topLeft.x + b.bottomRight.x);
            const double ym = 0.5 * (b.topLeft.y + b.bottomRight.y);

            // Any of the four children being absent is enough: a tile straddling the edge of an
            // availability region has some children that exist and some that do not, and the ones
            // that do not still need this tile standing in for them. Halving the bounds in
            // topLeft->bottomRight order matches child index order whichever way the axes run.
            for (int j = 0; j < 2 && promoted.count(tile.tileInfo) == 0; j++) {
                for (int i = 0; i < 2; i++) {
                    const RectCoord childBounds(Coord(system, i == 0 ? b.topLeft.x : xm, j == 0 ? b.topLeft.y : ym, 0),
                                                Coord(system, i == 0 ? xm : b.bottomRight.x, j == 0 ? ym : b.bottomRight.y, 0));
                    const Tiled2dMapTileInfo child(childBounds, tile.tileInfo.x * 2 + i, tile.tileInfo.y * 2 + j,
                                                   tile.tileInfo.t, tile.tileInfo.zoomIdentifier + 1, tile.tileInfo.zoomLevel);
                    if (isTileKnownUnavailable(child) || (promotesNotFound && notFoundTiles.count(child) != 0)) {
                        promoted.insert(tile.tileInfo);
                        break;
                    }
                }
            }
        }
    }
    return promoted;
}

template <class L, class R>
bool Tiled2dMapSource<L, R>::hasTileLoadingError(const Tiled2dMapTileInfo &tile) const {
    if (notFoundTiles.contains(tile)) {
        return true;
    }
    for (auto const &[index, errors] : errorTiles) {
        if (errors.contains(tile)) {
            return true;
        }
    }
    return false;
}

template <class L, class R>
void Tiled2dMapSource<L, R>::onVisibleTilesChanged(const std::vector<VisibleTilesLayer> &pyramid, bool enforceMultipleLevels,
                                                   int keepZoomLevelOffset) {
    if (!isLayerAttached) return;

    currentVisibleTiles.clear();

    const auto promotedTiles = computeAvailabilityPromotions(pyramid);

    size_t pyramidTileCount = 0;
    for (const auto &layer : pyramid) {
        pyramidTileCount += layer.visibleTiles.size();
    }
    currentVisibleTiles.reserve(pyramidTileCount);

    std::vector<PrioritizedTiled2dMapTileInfo> toAdd;
    toAdd.reserve(pyramidTileCount);

    // 3D selection already builds a refinement pyramid ordered by priority. In that mode every
    // generated layer is loading-relevant: sharp pose tiles load first, but coarse parents must also
    // be allowed to load and remain alive so fast camera movement does not expose empty terrain.
    // Terrain pose leaves are requested without parent fallbacks: once the leaves are ready the
    // parents are never drawn. Parents that are already loaded or cached still stand in for them.
    const bool leavesOnly = usesPoseTileCache();
    for (const auto &layer : pyramid) {
        const bool levelRelevant = leavesOnly ? layer.targetZoomLevelOffset == 0 :
                                   enforceMultipleLevels ||
                                   (layer.targetZoomLevelOffset <= 0 &&
                                    layer.targetZoomLevelOffset >=
                                        -effectiveNumDrawPreviousLayers(zoomInfo, forceDrawPreviousLayers)) ||
                                   layer.targetZoomLevelOffset == keepZoomLevelOffset;
        // Nothing promoted means an irrelevant level has nothing to contribute, so skip it whole
        // rather than testing every tile in it -- this is the common case and the hot path.
        if (!levelRelevant && promotedTiles.empty() && !leavesOnly) {
            continue;
        }
        for (auto const &tileInfo : layer.visibleTiles) {
            // A promoted tile stands in for target-level tiles that do not exist, so it is loading
            // relevant even when its level is not.
            if (!levelRelevant && promotedTiles.count(tileInfo.tileInfo) == 0) {
                // A loaded or cached parent costs no request, so it keeps covering the leaves.
                if (leavesOnly && (currentTiles.count(tileInfo.tileInfo) != 0 || restorePoseTile(tileInfo.tileInfo))) {
                    currentVisibleTiles.insert(tileInfo.tileInfo);
                }
                continue;
            }
            if (abs(tileInfo.tileInfo.t - layer.curT) > zoomInfo.numDrawPreviousOrLaterTLayers) {
                continue;
            }
            const bool newlyVisible = currentVisibleTiles.insert(tileInfo.tileInfo).second;
            // Flat pose leaves and fallback parents can name the same tile at different offsets.
            if (poseCameraActive && !displacedTerrainTileSelectionEnabled && !newlyVisible) {
                continue;
            }

            if (!currentTiles.contains(tileInfo.tileInfo) && !currentlyLoading.contains(tileInfo.tileInfo) && !hasTileLoadingError(tileInfo.tileInfo) &&
                !restorePoseTile(tileInfo.tileInfo)) {
                toAdd.push_back(tileInfo);
            }
        }
    }

    if (cachedTilePromotionEnabled && (zoomInfo.maskTile || shouldRetainLoadedTileUntilReplacementReady())) {
        std::unordered_set<Tiled2dMapTileInfo> cachePromotions;

        std::unordered_map<Tiled2dMapTileInfo, bool> tileAvailableFromCache;
        auto checkIsTileAvailableFromCache = [this, &tileAvailableFromCache](Tiled2dMapTileInfo tile) {
            if (auto it = tileAvailableFromCache.find(tile); it != tileAvailableFromCache.end()) {
                return it->second;
            }
            const bool isAvailable = this->isTileAvailableFromCache(tile);
            tileAvailableFromCache[tile] = isAvailable;
            return isAvailable;
        };

        int cachedTilePriorityBoost = 1'000'000;
        for (const auto &layer : pyramid) {
            for (auto const &tile : layer.visibleTiles) {
                if (currentVisibleTiles.contains(tile.tileInfo)
                    && !currentTiles.contains(tile.tileInfo) 
                    && !hasTileLoadingError(tile.tileInfo) 
                    && !checkIsTileAvailableFromCache(tile.tileInfo)) 
                {
                    // Note: this walk assumes a regular, quad-tree-like tile pyramid (like web mercator).
                    // We don't have a simple way to determine if layer config is regular.
                    // Pessimizing to the general case is too awkward; just ignore it, nothing too bad will
                    // happen if we get this wrong here.
                    auto parent = tile.tileInfo;
                    while (parent.zoomIdentifier > 0) {
                        parent.x /= 2;
                        parent.y /= 2;
                        parent.zoomIdentifier--;
                        if (currentVisibleTiles.contains(parent) || cachePromotions.contains(parent)) {
                            break;
                        }
                        if (checkIsTileAvailableFromCache(parent)) {
                            cachePromotions.insert(parent);
                            break;
                        }
                    }
                }
            }
        }
        for (auto &tileToAdd : toAdd) {
            if (checkIsTileAvailableFromCache(tileToAdd.tileInfo)) {
                tileToAdd.priority -= cachedTilePriorityBoost;
            }
        }
        if (!cachePromotions.empty()) {
            for (const auto &layer : pyramid) {
                for (auto const &tileInfo : layer.visibleTiles) {
                    if (!cachePromotions.contains(tileInfo.tileInfo)) {
                        continue;
                    }
                    currentVisibleTiles.insert(tileInfo.tileInfo);
                    if (!currentTiles.contains(tileInfo.tileInfo) && !currentlyLoading.contains(tileInfo.tileInfo) && !hasTileLoadingError(tileInfo.tileInfo)) {
                        toAdd.push_back({tileInfo.tileInfo, tileInfo.priority - cachedTilePriorityBoost });
                    }
                }
            }
        }
    }

    std::unordered_map<Tiled2dMapTileInfo, Tiled2dMapTileInfo> visibleTileInfos;
    std::unordered_set<Tiled2dMapTileInfo> loadingRelevantTiles;
    std::unordered_set<Tiled2dMapTileInfo> errorVisibleTiles;
    visibleTileInfos.reserve(pyramidTileCount);
    loadingRelevantTiles.reserve(pyramidTileCount);
    errorVisibleTiles.reserve(pyramidTileCount);

    for (const auto &layer : pyramid) {
        for (auto const &tile : layer.visibleTiles) {
            if (maskTileGeometryTileSelectionOptimizationEnabled && currentVisibleTiles.count(tile.tileInfo) == 0) {
                continue;
            }

            visibleTileInfos.insert_or_assign(tile.tileInfo, tile.tileInfo);
            errorVisibleTiles.insert(tile.tileInfo);

            if (abs(tile.tileInfo.t - layer.curT) <= zoomInfo.numDrawPreviousOrLaterTLayers || layer.isLastSingleCover) {
                loadingRelevantTiles.insert(tile.tileInfo);
            }
        }
    }

    currentPyramid = pyramid;
    currentKeepZoomLevelOffset = keepZoomLevelOffset;

    // we only remove tiles that are not visible anymore directly
    // tile from upper zoom levels will be removed as soon as the correct tiles are loaded if mask tiles is enabled
    std::vector<Tiled2dMapTileInfo> toRemove;

    int currentZoomLevelIdentifier = this->currentZoomLevelIdentifier;
    bool onlyCurrent = !zoomInfo.maskTile && effectiveNumDrawPreviousLayers(zoomInfo, forceDrawPreviousLayers) == 0;
    for (auto &[tileInfo, tileWrapper] : currentTiles) {
        bool found = false;

        // Pose leaves span many levels at once: any tile the pose still selects stays loaded.
        if ((poseCameraActive && currentVisibleTiles.count(tileInfo) != 0) ||
            (!onlyCurrent && tileInfo.zoomIdentifier <= currentZoomLevelIdentifier) ||
            (onlyCurrent && tileInfo.zoomIdentifier == currentZoomLevelIdentifier) ||
            tileInfo.zoomIdentifier == (currentZoomLevelIdentifier + keepZoomLevelOffset) || enforceMultipleLevels)
        {
            auto visibleTileIt = visibleTileInfos.find(tileInfo);
            if (visibleTileIt != visibleTileInfos.end()) {
                found = true;
                tileWrapper.tessellationFactor = visibleTileIt->second.tessellationFactor;
                tileWrapper.precisionMetric = visibleTileIt->second.precisionMetric;
            }
        }

        if (!found && shouldRetainTileUntilReplacementReady(tileInfo, pyramid)) {
            retainedFallbackTiles.insert(tileInfo);
            continue;
        }

        retainedFallbackTiles.erase(tileInfo);
        if (!found) {
            toRemove.push_back(tileInfo);
        }
    }

    for (const auto &removedTile : toRemove) {
        if (usesPoseTileCache() && readyTiles.count(removedTile) != 0) {
            const auto removed = currentTiles.find(removedTile);
            if (removed != currentTiles.end()) cachePoseTile(removedTile, removed->second.result);
        }
        currentTiles.erase(removedTile);
        currentlyLoading.erase(removedTile);
        retainedFallbackTiles.erase(removedTile);

        readyTiles.erase(removedTile);

        if (errorManager)
            errorManager->removeError(
                layerConfig->getTileUrl(removedTile.x, removedTile.y, removedTile.t, removedTile.zoomIdentifier));
    }

    for (auto it = currentlyLoading.begin(); it != currentlyLoading.end();) {
        bool found = false;
        if (it->first.zoomIdentifier <= currentZoomLevelIdentifier) {
            found = loadingRelevantTiles.count(it->first) != 0;
        }

        if (!found) {
            cancelLoad(it->first, it->second.loaderIndex);
            it = currentlyLoading.erase(it);
        } else
            it++;
    }

    for (auto &[loaderIndex, errors] : errorTiles) {
        for (auto it = errors.begin(); it != errors.end();) {
            const bool visible = errorVisibleTiles.count(it->first) != 0;
            if (!visible) {
                if (errorManager)
                    errorManager->removeError(
                        layerConfig->getTileUrl(it->first.x, it->first.y, it->first.t, it->first.zoomIdentifier));
                it = errors.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::sort(toAdd.begin(), toAdd.end());
    for (auto &queue : loadingQueues) {
        queue.clear();
    }
    if (loadingQueues.empty()) {
        // no loader (typically this means that the map layer setup is broken)
        for (auto &t : toAdd) {
            notFoundTiles.insert(t.tileInfo);
        }
    } else {
        // A mixed-detail pyramid can name a leaf again as another leaf's ancestor.
        // Keep the first (highest-priority) request after sorting, including fallback boosts.
        std::unordered_set<Tiled2dMapTileInfo> queuedTiles;
        queuedTiles.reserve(toAdd.size());
        for (auto &t : toAdd) {
            if (queuedTiles.insert(t.tileInfo).second) {
                loadingQueues[0].push_back(t.tileInfo);
            }
        }
    }
    scheduleFixedNumberOfLoadingTasks();
    // if we removed tiles, we potentially need to update the tilemasks - also if no new tile is loaded
    updateTileMasks();
    updateZoomLevelFades();
    publishTileStatistics();

    notifyTilesUpdates();
}

template <class L, class R>
bool Tiled2dMapSource<L, R>::shouldRetainTileUntilReplacementReady(const Tiled2dMapTileInfo &tileInfo,
                                                                   const std::vector<VisibleTilesLayer> &pyramid) const {
    if (!shouldRetainLoadedTileUntilReplacementReady() && !get3dTileDetailSelector().retainsTilesUntilReplacementReady()) {
        return false;
    }

    auto rectsIntersect = [](const RectCoord &lhs, const RectCoord &rhs) {
        const double lhsMinX = std::min(lhs.topLeft.x, lhs.bottomRight.x);
        const double lhsMaxX = std::max(lhs.topLeft.x, lhs.bottomRight.x);
        const double lhsMinY = std::min(lhs.topLeft.y, lhs.bottomRight.y);
        const double lhsMaxY = std::max(lhs.topLeft.y, lhs.bottomRight.y);
        const double rhsMinX = std::min(rhs.topLeft.x, rhs.bottomRight.x);
        const double rhsMaxX = std::max(rhs.topLeft.x, rhs.bottomRight.x);
        const double rhsMinY = std::min(rhs.topLeft.y, rhs.bottomRight.y);
        const double rhsMaxY = std::max(rhs.topLeft.y, rhs.bottomRight.y);

        return lhsMinX < rhsMaxX && lhsMaxX > rhsMinX && lhsMinY < rhsMaxY && lhsMaxY > rhsMinY;
    };

    bool hasIntersectingReplacement = false;
    for (const auto &layer : pyramid) {
        for (const auto &visibleTile : layer.visibleTiles) {
            const auto &visibleTileInfo = visibleTile.tileInfo;
            if (maskTileGeometryTileSelectionOptimizationEnabled && currentVisibleTiles.count(visibleTileInfo) == 0) {
                continue;
            }
            if (!rectsIntersect(tileInfo.bounds, visibleTileInfo.bounds)) {
                continue;
            }
            hasIntersectingReplacement = true;

            // Pose LOD changes in both directions, so finer tiles must also bridge a coarser replacement.
            const bool replacementReady = currentTiles.count(visibleTileInfo) != 0 && readyTiles.count(visibleTileInfo) != 0;
            if (!replacementReady) {
                // Crossfade previous-layers: a coarse retained tile's bounds can spuriously intersect
                // pyramid entries many zoom levels away (its bounds cover a huge area), which would
                // otherwise wait forever for a replacement it's already outside the previous-layers
                // window for and was never going to keep once ready anyway. Same-zoom candidates (the
                // non-crossfade "avoid flashing empty while loading" case) are unaffected.
                if (forceDrawPreviousLayers && tileInfo.zoomIdentifier != currentZoomLevelIdentifier &&
                    !isForcedPreviousLayer(zoomLevelInfos, zoomInfo, forceDrawPreviousLayers, currentZoomLevelIdentifier,
                                           tileInfo.zoomIdentifier)) {
                    continue;
                }
                return true;
            }
        }
    }

    return hasIntersectingReplacement && shouldRetainTileAfterReplacementReady(tileInfo);
}

template <class L, class R>
void Tiled2dMapSource<L, R>::insertLoadedTile(const Tiled2dMapTileInfo &tile, const R &result) {
    const auto &bounds = tile.bounds;
    PolygonCoord mask({bounds.topLeft, Coord(bounds.topLeft.systemIdentifier, bounds.bottomRight.x, bounds.topLeft.y, 0),
                       bounds.bottomRight, Coord(bounds.topLeft.systemIdentifier, bounds.topLeft.x, bounds.bottomRight.y, 0),
                       bounds.topLeft},
                      {});

    GPCPolygonHolder tilePolygon;
    gpc_set_polygon({mask}, tilePolygon.set());

    readyTiles.erase(tile);
    currentTiles.erase(tile);
    currentTiles.emplace(tile, TileWrapper<R>(result, std::vector<::PolygonCoord>{mask}, mask, std::move(tilePolygon),
                                              tile.tessellationFactor, tile.precisionMetric));
}

template <class L, class R> void Tiled2dMapSource<L, R>::applyPoseTileCacheTrim() {
    const uint64_t generation = TileCacheMemoryState::trimGeneration.load();
    // A trim empties the cache. Outside the pose camera the cache is never read: release it.
    if (generation != poseTileCacheTrimGeneration || !usesPoseTileCache()) {
        poseTileCacheTrimGeneration = generation;
        clearPoseTileCache();
        return;
    }
    // A smaller budget applies to the tiles already cached as well.
    evictPoseTilesOverBudget();
}

template <class L, class R> void Tiled2dMapSource<L, R>::dropOldestPoseTile() {
    const auto oldest = poseTileCache.find(poseTileCacheOrder.back());
    poseTileCacheBytes -= oldest->second.bytes;
    TileCacheMemoryState::poseTileCacheBytes -= static_cast<int64_t>(oldest->second.bytes);
    poseTileCache.erase(oldest);
    poseTileCacheOrder.pop_back();
}

template <class L, class R> void Tiled2dMapSource<L, R>::evictPoseTilesOverBudget() {
    // The budget covers all sources together. Each source evicts its own oldest tiles while the total exceeds it.
    while (!poseTileCacheOrder.empty() &&
           TileCacheMemoryState::poseTileCacheBytes.load() > std::max<int64_t>(0, TileCacheMemoryState::poseTileCacheBudgetBytes.load())) {
        dropOldestPoseTile();
    }
}

template <class L, class R>
void Tiled2dMapSource<L, R>::cachePoseTile(const Tiled2dMapTileInfo &tileInfo, const R &result) {
    applyPoseTileCacheTrim();
    const auto budget = static_cast<size_t>(std::max<int64_t>(0, TileCacheMemoryState::poseTileCacheBudgetBytes.load()));
    const auto existing = poseTileCache.find(tileInfo);
    if (existing != poseTileCache.end()) {
        poseTileCacheBytes -= existing->second.bytes;
        TileCacheMemoryState::poseTileCacheBytes -= static_cast<int64_t>(existing->second.bytes);
        poseTileCacheOrder.erase(existing->second.order);
        poseTileCache.erase(existing);
    }
    const size_t bytes = poseCacheBytes(result);
    if (bytes > budget) return;
    poseTileCacheOrder.push_front(tileInfo);
    poseTileCache.emplace(tileInfo, PoseCachedTile{result, poseTileCacheOrder.begin(), bytes});
    poseTileCacheBytes += bytes;
    TileCacheMemoryState::poseTileCacheBytes += static_cast<int64_t>(bytes);
    evictPoseTilesOverBudget();
}

template <class L, class R> bool Tiled2dMapSource<L, R>::restorePoseTile(const Tiled2dMapTileInfo &tileInfo) {
    // Only the pose camera keeps the cache current (refresh and expiry run on reload, not here).
    if (!usesPoseTileCache()) return false;
    const auto cached = poseTileCache.find(tileInfo);
    if (cached == poseTileCache.end()) return false;
    // The layer builds the graphics again and reports the tile ready; nothing is requested.
    insertLoadedTile(tileInfo, cached->second.result);
    poseTileCacheBytes -= cached->second.bytes;
    TileCacheMemoryState::poseTileCacheBytes -= static_cast<int64_t>(cached->second.bytes);
    poseTileCacheOrder.erase(cached->second.order);
    poseTileCache.erase(cached);
    return true;
}

template <class L, class R> void Tiled2dMapSource<L, R>::clearPoseTileCache() {
    TileCacheMemoryState::poseTileCacheBytes -= static_cast<int64_t>(poseTileCacheBytes);
    poseTileCache.clear();
    poseTileCacheOrder.clear();
    poseTileCacheBytes = 0;
}

template <class L, class R> void Tiled2dMapSource<L, R>::scheduleSurroundRefinementIfIdle() {
    if (poseSurroundRefinementScheduled || !usesPoseTileCache() || !lastCameraInput) return;
    poseSurroundRefinementScheduled = true;
    const auto self = std::dynamic_pointer_cast<Tiled2dMapSource>(weak_from_this().lock());
    if (!mailbox || !self) {
        refineSurroundIfIdle();
        return;
    }
    // Queued behind the tiles still waiting in the mailbox, so a burst of ready tiles checks once.
    WeakActor<Tiled2dMapSource>(mailbox, self).message(MFN(&Tiled2dMapSource::refineSurroundIfIdle));
}

template <class L, class R> void Tiled2dMapSource<L, R>::refineSurroundIfIdle() {
    poseSurroundRefinementScheduled = false;
    // Coarse surround 8 levels below the desired level at first, 3 at the finest.
    constexpr int maxPoseSurroundRefinement = 5;
    if (!usesPoseTileCache() || !lastCameraInput || poseSurroundRefinement >= maxPoseSurroundRefinement) return;
    if (!currentlyLoading.empty()) return;
    for (const auto &queue : loadingQueues) {
        if (!queue.empty()) return;
    }
    for (const auto &tile : currentVisibleTiles) {
        if (readyTiles.count(tile) != 0 || notFoundTiles.count(tile) != 0) continue;
        bool failed = false;
        for (const auto &[loaderIndex, errors] : errorTiles) failed = failed || errors.count(tile) != 0;
        if (!failed) return;
    }
    poseSurroundRefinement++;
    lastCameraInputHash = -1;
    const auto input = *lastCameraInput;
    get3dTileSelection().onCameraChange(*this, input.viewMatrix, input.projectionMatrix, input.origin, input.verticalFov,
                                        input.horizontalFov, input.width, input.height, input.focusPointAltitude,
                                        input.focusPointPosition, input.zoom, input.cameraPosition, input.cameraMode);
    // A step that needs no new tile leaves the source idle: take the next one right away.
    scheduleSurroundRefinementIfIdle();
}

template <class L, class R> void Tiled2dMapSource<L, R>::pruneRetainedFallbackTiles() {
    std::vector<Tiled2dMapTileInfo> toRemove;
    for (const auto &tileInfo : retainedFallbackTiles) {
        if (!shouldRetainTileUntilReplacementReady(tileInfo, currentPyramid)) {
            toRemove.push_back(tileInfo);
        }
    }

    if (toRemove.empty()) {
        return;
    }

    for (const auto &tileInfo : toRemove) {
        retainedFallbackTiles.erase(tileInfo);
        if (usesPoseTileCache() && readyTiles.count(tileInfo) != 0) {
            const auto removed = currentTiles.find(tileInfo);
            if (removed != currentTiles.end()) cachePoseTile(tileInfo, removed->second.result);
        }
        currentTiles.erase(tileInfo);
        readyTiles.erase(tileInfo);

        if (errorManager) {
            errorManager->removeError(layerConfig->getTileUrl(tileInfo.x, tileInfo.y, tileInfo.t, tileInfo.zoomIdentifier));
        }
    }

    updateTileMasks();
    notifyTilesUpdates();
}

template <class L, class R> void Tiled2dMapSource<L, R>::scheduleFixedNumberOfLoadingTasks() {
    // strictly prioritize by loader index; the fallback loaders must not block the primary loader.
    // alternatively we could e.g. have a max number of ongoing loads per loader.
    for (size_t loaderIndex = 0; loaderIndex < loadingQueues.size(); ++loaderIndex) {
        auto &queue = loadingQueues[loaderIndex];
        while (!queue.empty() && currentlyLoading.size() < maxConcurrentTileLoads) {
            performLoadingTask(queue.front(), loaderIndex);
            queue.pop_front();
        }
    }
}

template <class L, class R> void Tiled2dMapSource<L, R>::performLoadingTask(Tiled2dMapTileInfo tile, size_t loaderIndex) {
    if (!isLayerAttached || currentlyLoading.count(tile) != 0)
        return;

    // Availability may have arrived after this tile was queued. Do not discover known
    // missing tiles through HTTP, or keep them blocking offscreen readiness.
    if (isTileKnownUnavailable(tile)) {
        currentVisibleTiles.erase(tile);
        errorTiles[loaderIndex].erase(tile);
        return;
    }

    if (currentVisibleTiles.count(tile) == 0) {
        errorTiles[loaderIndex].erase(tile);
        return;
    }

    std::weak_ptr<Tiled2dMapSource> weakSelfPtr = std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this());

    const uint64_t requestId = ++nextLoadRequestId;
    currentlyLoading.insert({tile, LoadingInfo{loaderIndex, requestId}});
    std::string layerName = layerConfig->getLayerName();
    readyTiles.erase(tile);
    loadDataAsync(tile, loaderIndex).then([loaderIndex, requestId, tile, weakSelfPtr, layerName](::djinni::Future<L> result) {
        auto strongSelf = weakSelfPtr.lock();
        if (strongSelf) {
            strongSelf->onAsyncLoad(tile, loaderIndex, requestId, false, result.get());
        }
    });
}

template <class L, class R>
void Tiled2dMapSource<L, R>::onAsyncLoad(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, bool isRefresh, L res) {
    auto actor = Actor<Tiled2dMapSource>(mailbox, std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this()));
    if (res->status == LoaderStatus::OK) {
        const bool expectingRefresh = res->refresh != nullptr;

        if (isRefresh && !res->data) {
            // No data result in refresh means do nothing. 
            // Note that we cannot generally ignore no data results, e.g. the GeoJSONVT Loader returns no data always.
            if (!expectingRefresh) {
                actor.message(MFN(&Tiled2dMapSource::didLoadNoData), tile, loaderIndex, requestId);
            }
        } else if (hasExpensivePostLoadingTask()) {
            auto stopToken = actor.syncAccess([tile, requestId](auto source) -> std::optional<std::stop_token> {
                if (source->isCurrentLoadingRequest(tile, requestId)) {
                    auto loading = source->currentlyLoading.find(tile);
                    // If a postLoadingTask was running, stop it now (discarding its result).
                    if (loading->second.stopPostLoadingTask.has_value()) {
                        loading->second.stopPostLoadingTask->request_stop();
                    }
                    loading->second.stopPostLoadingTask = std::stop_source{};
                    return loading->second.stopPostLoadingTask->get_token();
                }
                return std::nullopt;
            });
            if (!stopToken) {
                return;
            }

            auto strongScheduler = scheduler.lock();
            if (strongScheduler) {
                std::weak_ptr<Tiled2dMapSource> weakSelfPtr = std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this());
                WeakActor<Tiled2dMapSource> weakActor = WeakActor<Tiled2dMapSource>(mailbox, weakSelfPtr);
                strongScheduler->addTask(std::make_shared<LambdaTask>(
                    TaskConfig("Tiled2dMapSource_postLoadingTask", 0.0, TaskPriority::NORMAL, ExecutionEnvironment::COMPUTATION),
                    [tile, loaderIndex, requestId, weakSelfPtr, weakActor, res, stopToken=*stopToken, expectingRefresh] {
                        auto strongSelf = weakSelfPtr.lock();
                        if (!strongSelf || stopToken.stop_requested()) {
                            return;
                        }
                        try {
                            auto result = strongSelf->postLoadingTask(res, tile, requestId, stopToken);
                            if (stopToken.stop_requested()) {
                                return;
                            }
                            weakActor.message(MFN(&Tiled2dMapSource::didLoad), tile, loaderIndex, requestId, expectingRefresh, stopToken, std::move(result));
                        } catch (const std::exception &e) {
                            weakActor.message(MFN(&Tiled2dMapSource::didFailPostLoading), tile, loaderIndex, requestId, expectingRefresh, stopToken, e.what());
                        }
                    }));
            }
        } else {
            const bool isCurrent = actor.syncAccess([tile, requestId](auto source) {
                return source->isCurrentLoadingRequest(tile, requestId);
            });
            if (!isCurrent) {
                return;
            }

            try {
                actor.message(MFN(&Tiled2dMapSource::didLoad), tile, loaderIndex, requestId, expectingRefresh, std::nullopt,
                              postLoadingTask(res, tile, requestId, std::stop_token{}));
            } catch (const std::exception &e) {
                actor.message(MFN(&Tiled2dMapSource::didFailPostLoading), tile, loaderIndex, requestId, expectingRefresh, std::nullopt, e.what());
            }
        }
        if (expectingRefresh) {
            std::weak_ptr<Tiled2dMapSource> weakSelfPtr = std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this());
            getDataRefreshFuture(res).then([=](djinni::Future<L> result) {
                auto strongSelf = weakSelfPtr.lock();
                if (strongSelf) {
                    strongSelf->onAsyncLoad(tile, loaderIndex, requestId, true, result.get());
                }
            });
        }
    } else {
        if (!isRefresh) {
            actor.message(MFN(&Tiled2dMapSource::didFailToLoad), tile, loaderIndex, requestId, res->status, res->errorCode);
        } else {
            // Ignore error in refresh; this effectively assumes stale-if-error. Is this ok? Otherwise we have to ensure that network-retries do not first reload from cache, that would be pointless.
            actor.message(MFN(&Tiled2dMapSource::didLoadNoData), tile, loaderIndex, requestId);
        }
    }
}

template <class L, class R>
void Tiled2dMapSource<L, R>::didLoadNoData(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId) {
    auto loading = currentlyLoading.find(tile);
    if (loading == currentlyLoading.end() || loading->second.loaderIndex != loaderIndex ||
        loading->second.requestId != requestId) {
        return;
    }
    if (loading->second.stopPostLoadingTask.has_value()) {
        // if there is an ongoing post loading task, await its result and only then mark this load as done.
        loading->second.refreshDoneWithoutData = true;
    } else {
        currentlyLoading.erase(loading);
        scheduleFixedNumberOfLoadingTasks();
        publishTileStatistics();
        notifyTilesUpdates();
    }
}

template <class L, class R>
void Tiled2dMapSource<L, R>::didLoad(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, bool expectingRefresh, std::optional<std::stop_token> postLoadStopToken, const R &result) {
    auto loading = currentlyLoading.find(tile);
    if (loading == currentlyLoading.end() || loading->second.loaderIndex != loaderIndex ||
        loading->second.requestId != requestId) {
        return;
    }
    if (postLoadStopToken.has_value() && postLoadStopToken->stop_requested()) {
        return;
    }
    assert(!postLoadStopToken.has_value() || postLoadStopToken == loading->second.stopPostLoadingTask->get_token());
    loading->second.stopPostLoadingTask = std::nullopt;

    if (!expectingRefresh || loading->second.refreshDoneWithoutData) {
        currentlyLoading.erase(loading);
        scheduleFixedNumberOfLoadingTasks();
    }

    const bool isVisible = currentVisibleTiles.count(tile);
    if (!isVisible) {
        errorTiles[loaderIndex].erase(tile);
        publishTileStatistics();
        notifyTilesUpdates();
        return;
    }

    auto errorManager = this->errorManager;

    if (errorManager) {
        errorManager->removeError(layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier));
    }

    insertLoadedTile(tile, result);

    errorTiles[loaderIndex].erase(tile);

    scheduleTileMasksUpdate();
}

template <class L, class R>
void Tiled2dMapSource<L, R>::didFailPostLoading(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId, bool expectingRefresh, std::optional<std::stop_token> postLoadStopToken, std::string errorMsg) {
    LogError << "Failed post-loading for tile " << tile.to_string_short() << " with error " <<= errorMsg;

    auto loading = currentlyLoading.find(tile);
    if (loading == currentlyLoading.end() || loading->second.loaderIndex != loaderIndex ||
        loading->second.requestId != requestId) {
        return;
    }
    if (postLoadStopToken.has_value() && postLoadStopToken->stop_requested()) {
        return;
    }
    loading->second.stopPostLoadingTask = std::nullopt;

    if (!expectingRefresh || loading->second.refreshDoneWithoutData) {
        didFailToLoad(tile, loaderIndex, requestId, LoaderStatus::ERROR_OTHER, std::nullopt);
    }
}

template <class L, class R>
void Tiled2dMapSource<L, R>::didFailToLoad(Tiled2dMapTileInfo tile, size_t loaderIndex, uint64_t requestId,
                                           const LoaderStatus &status, const std::optional<std::string> &errorCode) {
    auto loading = currentlyLoading.find(tile);
    if (loading == currentlyLoading.end() || loading->second.loaderIndex != loaderIndex ||
        loading->second.requestId != requestId) {
        return;
    }
    currentlyLoading.erase(loading);

    const bool isVisible = currentVisibleTiles.count(tile);
    if (!isVisible) {
        errorTiles[loaderIndex].erase(tile);
        scheduleFixedNumberOfLoadingTasks();
        publishTileStatistics();
        notifyTilesUpdates();
        return;
    }

    auto errorManager = this->errorManager;

    switch (status) {
    case LoaderStatus::OK: {
        assert(false);
        break;
    }
    case LoaderStatus::NOOP: {
        errorTiles[loaderIndex].erase(tile);

        auto newLoaderIndex = loaderIndex + 1;
        if (newLoaderIndex < loadingQueues.size()) {
            loadingQueues[newLoaderIndex].push_back(tile);
            break;
        } else {
            [[fallthrough]]; // no more loaders, treat this same as not found.
        }
    }
    case LoaderStatus::ERROR_400:
    case LoaderStatus::ERROR_404: {
        notFoundTiles.insert(tile);

        errorTiles[loaderIndex].erase(tile);

        // Request the parent of a missing terrain pose leaf now; the pose may not change again.
        if (usesPoseTileCache()) {
            onVisibleTilesChanged(currentPyramid, false, currentKeepZoomLevelOffset);
        }

        if (errorManager) {
            errorManager->addTiledLayerError(TiledLayerError(status, errorCode, layerName,
                                                             layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier),
                                                             false, tile.bounds));
        }
        break;
    }

    case LoaderStatus::ERROR_TIMEOUT:
    case LoaderStatus::ERROR_OTHER:
    case LoaderStatus::ERROR_NETWORK: {
        const auto now = DateHelper::currentTimeMillis();
        int64_t delay = 0;
        if (errorTiles[loaderIndex].count(tile) != 0) {
            errorTiles[loaderIndex].at(tile).lastLoad = now;
            errorTiles[loaderIndex].at(tile).delay = std::min(2 * errorTiles[loaderIndex].at(tile).delay, MAX_WAIT_TIME);
        } else {
            errorTiles[loaderIndex][tile] = {now, MIN_WAIT_TIME};
        }
        delay = errorTiles[loaderIndex].at(tile).delay;

        if (errorManager) {
            errorManager->addTiledLayerError(TiledLayerError(status, errorCode, layerConfig->getLayerName(),
                                                             layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier),
                                                             true, tile.bounds));
        }

        if (!nextDelayTaskExecution || nextDelayTaskExecution > now + delay) {
            nextDelayTaskExecution = now + delay;

            auto taskIdentifier = "Tiled2dMapSource_loadingErrorTask";

            auto strongScheduler = scheduler.lock();
            if (strongScheduler) {
                auto weakActor =
                    WeakActor<Tiled2dMapSource>(mailbox, std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this()));
                strongScheduler->addTask(
                    std::make_shared<LambdaTask>(TaskConfig(taskIdentifier, delay, TaskPriority::LOW, ExecutionEnvironment::IO),
                                                 [weakActor] { weakActor.message(MFN(&Tiled2dMapSource::performDelayedTasks)); }));
            }
        }
        break;
    }
    }
    scheduleFixedNumberOfLoadingTasks();
    publishTileStatistics();
    notifyTilesUpdates();
}

template <class L, class R> void Tiled2dMapSource<L, R>::performDelayedTasks() {
    nextDelayTaskExecution = std::nullopt;
    if (!isLayerAttached) return;

    const auto now = DateHelper::currentTimeMillis();
    int64_t minDelay = std::numeric_limits<int64_t>::max();

    std::vector<std::pair<int, Tiled2dMapTileInfo>> toLoad;

    for (auto &[loaderIndex, errors] : errorTiles) {
        for (auto &[tile, errorInfo] : errors) {
            const auto retryAt = errorInfo.lastLoad + errorInfo.delay;
            if (retryAt <= now) {
                toLoad.push_back({loaderIndex, tile});
            } else {
                minDelay = std::min(minDelay, retryAt - now);
            }
        }
    }

    for (auto &[loaderIndex, tile] : toLoad) {
        performLoadingTask(tile, loaderIndex);
    }
    if (!toLoad.empty()) {
        publishTileStatistics();
    }

    if (minDelay != std::numeric_limits<int64_t>::max()) {
        nextDelayTaskExecution = now + minDelay;

        auto taskIdentifier = "Tiled2dMapSource_loadingErrorTask";

        auto strongScheduler = scheduler.lock();
        if (strongScheduler) {
            auto weakActor = WeakActor<Tiled2dMapSource>(mailbox, std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this()));
            strongScheduler->addTask(
                std::make_shared<LambdaTask>(TaskConfig(taskIdentifier, minDelay, TaskPriority::LOW, ExecutionEnvironment::IO),
                                             [weakActor] { weakActor.message(MFN(&Tiled2dMapSource::performDelayedTasks)); }));
        }
    }
}

template <class L, class R> void Tiled2dMapSource<L, R>::updateTileMasks() {
    tileMasksUpdateScheduled = false;

    if (!zoomInfo.maskTile) {
        for (auto it = currentTiles.rbegin(); it != currentTiles.rend(); it++) {
            auto &[tileInfo, tileWrapper] = *it;
            if (readyTiles.count(tileInfo) == 0) {
                tileWrapper.state = TileState::IN_SETUP;
            } else {
                tileWrapper.state = TileState::VISIBLE;
            }
        }
        return;
    }

    if (maskTileGeometryTileSelectionOptimizationEnabled) {
        if (currentTiles.empty() && outdatedTiles.empty()) {
            return;
        }

        GPCPolygonHolder currentTileMask;

        GPCPolygonHolder currentViewBoundsPolygon;
        gpc_set_polygons(currentViewBounds, currentViewBoundsPolygon.set());

        auto addTileToMask = [&](const TileWrapper<R> &tileWrapper) {
            GPCPolygonHolder tilePolygon;
            gpc_set_polygon({tileWrapper.tileBounds}, tilePolygon.set());
            if (!currentTileMask) {
                currentTileMask = std::move(tilePolygon);
                return;
            }

            GPCPolygonHolder nextTileMask;
            gpc_polygon_clip(GPC_UNION, currentTileMask.get(), tilePolygon.get(), nextTileMask.set());
            currentTileMask = std::move(nextTileMask);
        };

        auto applyTileMask = [&](const Tiled2dMapTileInfo &tileInfo, TileWrapper<R> &tileWrapper, bool currentVisible) {
            GPCPolygonHolder polygonDiffOwned;
            gpc_polygon *polygonDiff = tileWrapper.tilePolygon.get();
            if (currentTileMask) {
                gpc_polygon_clip(GPC_DIFF, tileWrapper.tilePolygon.get(), currentTileMask.get(), polygonDiffOwned.set());
                polygonDiff = polygonDiffOwned.get();
            }

            if (polygonDiff->contour == nullptr) {
                tileWrapper.state = TileState::CACHED;
                return;
            }

            if (!currentVisible) {
                GPCPolygonHolder resultingMask;
                gpc_polygon_clip(GPC_INT, polygonDiff, currentViewBoundsPolygon.get(), resultingMask.set());
                if (!resultingMask) {
                    tileWrapper.state = TileState::CACHED;
                    return;
                }
            }

            tileWrapper.masks = currentTileMask ? gpc_get_polygon_coord(polygonDiff, tileInfo.bounds.topLeft.systemIdentifier)
                                                : std::vector<PolygonCoord>{tileWrapper.tileBounds};
            tileWrapper.state = TileState::VISIBLE;
            addTileToMask(tileWrapper);
        };

        for (auto it = currentTiles.rbegin(); it != currentTiles.rend(); it++) {
            auto &[tileInfo, tileWrapper] = *it;
            tileWrapper.state = TileState::CACHED;
            if (readyTiles.count(tileInfo) == 0) {
                tileWrapper.masks = {tileWrapper.tileBounds};
                tileWrapper.state = TileState::IN_SETUP;
                continue;
            }

            if (currentVisibleTiles.count(tileInfo) != 0) {
                applyTileMask(tileInfo, tileWrapper, true);
            }
        }

        for (auto it = currentTiles.rbegin(); it != currentTiles.rend(); it++) {
            auto &[tileInfo, tileWrapper] = *it;
            if (currentVisibleTiles.count(tileInfo) != 0 || readyTiles.count(tileInfo) == 0) {
                continue;
            }

            applyTileMask(tileInfo, tileWrapper, false);
        }

        return;
    }

    if (currentTiles.empty() && outdatedTiles.empty()) {
        return;
    }

    const int currentZoomLevelIdentifier = this->currentZoomLevelIdentifier;

    GPCPolygonHolder currentViewBoundsPolygon;
    gpc_set_polygons(currentViewBounds, currentViewBoundsPolygon.set());
    TileMaskBounds viewBounds;
    viewBounds.add(currentViewBounds);

    // Ground drawn by the tiles handled so far (finer levels first), as disjoint rectangles. Each
    // further tile only draws what is left of it, so the cost per tile follows the few tiles it
    // overlaps instead of the complexity of a union polygon of all tiles.
    std::vector<TileMaskRect> covered;

    auto isOnScreen = [&](const std::vector<TileMaskRect> &pieces, int32_t systemIdentifier) {
        std::vector<::PolygonCoord> candidates;
        for (const auto &piece : pieces) {
            TileMaskBounds pieceBounds;
            pieceBounds.add(piece.minX, piece.minY);
            pieceBounds.add(piece.maxX, piece.maxY);
            if (pieceBounds.overlaps(viewBounds)) {
                candidates.push_back(piece.toPolygon(systemIdentifier));
            }
        }
        if (candidates.empty()) {
            return false;
        }
        GPCPolygonHolder candidatePolygon;
        gpc_set_polygons(candidates, candidatePolygon.set());
        GPCPolygonHolder intersection;
        gpc_polygon_clip(GPC_INT, candidatePolygon.get(), currentViewBoundsPolygon.get(), intersection.set());
        return static_cast<bool>(intersection);
    };

    for (auto it = currentTiles.rbegin(); it != currentTiles.rend(); it++) {
        auto &[tileInfo, tileWrapper] = *it;

        tileWrapper.state = TileState::VISIBLE;

        if (readyTiles.count(tileInfo) == 0) {
            tileWrapper.masks = {tileWrapper.tileBounds};
            tileWrapper.state = TileState::IN_SETUP;
            continue;
        }

        const auto tileRect = TileMaskRect::fromBounds(tileInfo.bounds);
        auto pieces = TileMaskRects::uncovered(tileRect, covered);

        if (tileInfo.zoomIdentifier == currentZoomLevelIdentifier) {
            // Tiles of the current level draw in full.
            tileWrapper.masks = {tileWrapper.tileBounds};
        } else {
            if (pieces.empty() || !isOnScreen(pieces, tileInfo.bounds.topLeft.systemIdentifier)) {
                tileWrapper.state = TileState::CACHED;
                continue;
            }
            tileWrapper.masks.clear();
            tileWrapper.masks.reserve(pieces.size());
            for (const auto &piece : pieces) {
                tileWrapper.masks.push_back(piece.toPolygon(tileInfo.bounds.topLeft.systemIdentifier));
            }
        }

        covered.insert(covered.end(), pieces.begin(), pieces.end());
    }
}

template <class L, class R> void Tiled2dMapSource<L, R>::setTileReady(const Tiled2dMapVersionedTileInfo &tile) {
    bool needsUpdate = false;

    if (readyTiles.count(tile.tileInfo) == 0) {
        if (currentTiles.count(tile.tileInfo) != 0) {
            readyTiles.insert(tile.tileInfo);
            outdatedTiles.erase(tile.tileInfo);
            needsUpdate = true;
        }
    }

    if (!needsUpdate) {
        return;
    }

    pruneRetainedFallbackTiles();
    scheduleTileMasksUpdate();
    scheduleSurroundRefinementIfIdle();
}

template <class L, class R> void Tiled2dMapSource<L, R>::scheduleTileMasksUpdate() {
    if (tileMasksUpdateScheduled) {
        return;
    }
    tileMasksUpdateScheduled = true;
    const auto self = std::dynamic_pointer_cast<Tiled2dMapSource>(weak_from_this().lock());
    // Without masks the update is trivial; without an actor there is nothing to queue behind.
    if (!zoomInfo.maskTile || !mailbox || !self) {
        applyScheduledTileMasksUpdate();
        return;
    }
    WeakActor<Tiled2dMapSource>(mailbox, self).message(MFN(&Tiled2dMapSource::applyScheduledTileMasksUpdate));
}

template <class L, class R> void Tiled2dMapSource<L, R>::applyScheduledTileMasksUpdate() {
    // A synchronous update in between (new visible tiles, pruned fallbacks) already covered it.
    if (!tileMasksUpdateScheduled) {
        return;
    }
    updateTileMasks();
    updateZoomLevelFades();
    publishTileStatistics();
    notifyTilesUpdates();
}

template <class L, class R> void Tiled2dMapSource<L, R>::setTilesReady(const std::vector<Tiled2dMapVersionedTileInfo> &tiles) {
    bool needsUpdate = false;

    for (auto const &tile : tiles) {
        if (readyTiles.count(tile.tileInfo) == 0 || outdatedTiles.count(tile.tileInfo) > 0) {
            const auto &tileEntry = currentTiles.find(tile.tileInfo);
            if (tileEntry != currentTiles.end()) {
                if (!zoomInfo.maskTile) {
                    tileEntry->second.state = TileState::VISIBLE;
                }
                readyTiles.insert(tile.tileInfo);
                outdatedTiles.erase(tile.tileInfo);
                needsUpdate = true;
            }
        }
    }

    if (!needsUpdate) {
        return;
    }

    pruneRetainedFallbackTiles();
    updateTileMasks();
    updateZoomLevelFades();
    publishTileStatistics();
    notifyTilesUpdates();
    scheduleSurroundRefinementIfIdle();
}

template <class L, class R> void Tiled2dMapSource<L, R>::updateZoomLevelFades() {}

template <class L, class R> void Tiled2dMapSource<L, R>::setMinZoomLevelIdentifier(std::optional<int32_t> value) {
    minZoomLevelIdentifier = value;
}

template <class L, class R> void Tiled2dMapSource<L, R>::setMaxZoomLevelIdentifier(std::optional<int32_t> value) {
    maxZoomLevelIdentifier = value;
}

template <class L, class R> std::optional<int32_t> Tiled2dMapSource<L, R>::getMinZoomLevelIdentifier() {
    return minZoomLevelIdentifier;
}

template <class L, class R> std::optional<int32_t> Tiled2dMapSource<L, R>::getMaxZoomLevelIdentifier() {
    return maxZoomLevelIdentifier;
}

template <class L, class R> void Tiled2dMapSource<L, R>::setZoomLevelScaleFactor(float value) {
    const float clampedValue = std::clamp(value, 0.05f, 8.0f);
    if (std::abs(zoomInfo.zoomLevelScaleFactor - clampedValue) < 0.0001f) {
        return;
    }

    zoomInfo.zoomLevelScaleFactor = clampedValue;
    lastVisibleTilesHash = -1;
    lastCameraInputHash = -1;
}

template <class L, class R> void Tiled2dMapSource<L, R>::setLayerAttached(bool attached) {
    isLayerAttached = attached;
    lastVisibleTilesHash = -1;
    lastCameraInputHash = -1;
    if (attached) return;

    clearPoseTileCache();

    // Invalidate requests before cancellation: loaders may complete synchronously in cancel().
    auto pending = std::move(currentlyLoading);
    currentlyLoading.clear();
    for (auto &queue : loadingQueues) queue.clear();
    currentVisibleTiles.clear();
    for (const auto &[loaderIndex, errors] : errorTiles) {
        for (const auto &[tile, error] : errors) {
            if (errorManager) {
                errorManager->removeError(layerConfig->getTileUrl(tile.x, tile.y, tile.t, tile.zoomIdentifier));
            }
        }
    }
    errorTiles.clear();
    nextDelayTaskExecution = std::nullopt;
    for (const auto &[tile, loading] : pending) {
        cancelLoad(tile, loading.loaderIndex);
    }
    publishTileStatistics();
}

template <class L, class R> void Tiled2dMapSource<L, R>::pause() { isPaused = true; }

template <class L, class R> void Tiled2dMapSource<L, R>::resume() { isPaused = false; }

template <class L, class R> void Tiled2dMapSource<L, R>::setTileLoadingPaused(bool paused) {
    isTileLoadingPaused = paused;
    if (!paused) {
        // Force the next onCameraChange to run a full selection walk after the pause.
        lastCameraInputHash = -1;
    }
}

template <class L, class R> void Tiled2dMapSource<L, R>::publishTileStatistics() {
    if (!statisticsRepublisherRegistered && mailbox) {
        // Enabling statistics later asks this source for its current tile set on its own mailbox.
        statisticsRepublisherRegistered = true;
        auto actor = WeakActor<Tiled2dMapSource>(mailbox, std::dynamic_pointer_cast<Tiled2dMapSource>(shared_from_this()));
        TiledSourceStatisticsState::registerSource(this,
                                                   [actor]() { actor.message(MFN(&Tiled2dMapSource::publishTileStatistics)); });
    }
    if (!TiledSourceStatisticsState::enabled()) {
        return;
    }
    if (!isLayerAttached) {
        // A detached source keeps its tiles for reattachment but needs none for the view.
        TiledSourceStatisticsState::clear(this);
        return;
    }
    int32_t ready = 0;
    std::unordered_map<int32_t, int32_t> perLevel;
    for (const auto &tile : currentVisibleTiles) {
        ++perLevel[tile.zoomIdentifier];
        if (currentTiles.count(tile) != 0 && readyTiles.count(tile) != 0) {
            ++ready;
        }
    }
    TiledSourceStatisticsState::report(
        // The layer config names the style source; the source name is shared by a layer's sources.
        this, TiledSourceStatistics(layerConfig ? layerConfig->getLayerName() : layerName,
                                    static_cast<int32_t>(currentVisibleTiles.size()), ready,
                                    static_cast<int32_t>(currentlyLoading.size()), std::move(perLevel)));
}

template <class L, class R>::LayerReadyState Tiled2dMapSource<L, R>::isReadyToRenderOffscreen() {
    if (!receivedVisibleBounds) {
        return LayerReadyState::NOT_READY;
    }

    if (!notFoundTiles.empty()) {
        return LayerReadyState::ERROR;
    }

    for (const auto &[_, errors] : errorTiles) {
        if (!errors.empty()) {
            return LayerReadyState::ERROR;
        }
    }

    if (!currentlyLoading.empty()) {
        return LayerReadyState::NOT_READY;
    }

    // Loaded DEM tiles refine a terrain pose selection on the next camera update. A cache can serve
    // every tile at once, so all tiles may be ready before the selection has seen them.
    if (selectedTerrainRevision && terrainElevationProvider && terrainElevationProvider->getSelectionRevision() != *selectedTerrainRevision) {
        return LayerReadyState::NOT_READY;
    }

    for (const auto &visible : currentVisibleTiles) {
        if (currentTiles.count(visible) == 0) {
            return LayerReadyState::NOT_READY;
        }
        if (readyTiles.count(visible) == 0) {
            return LayerReadyState::NOT_READY;
        }
    }

    if (!mailbox->isEmpty()) {
        return LayerReadyState::NOT_READY;
    }

    return LayerReadyState::READY;
}

template <class L, class R> void Tiled2dMapSource<L, R>::setErrorManager(const std::shared_ptr<::ErrorManager> &errorManager) {
    this->errorManager = errorManager;
}

template <class L, class R> void Tiled2dMapSource<L, R>::forceReload() {

    // set delay to 0 for all error tiles
    std::vector<std::pair<Tiled2dMapTileInfo, size_t>> newLoadingTasks;
    for (auto &[loaderIndex, errors] : errorTiles) {
        for (auto &[tile, errorInfo] : errors) {
            errorInfo.delay = 1;
            newLoadingTasks.emplace_back(tile, loaderIndex);
        }
    }
    for (const auto &[tile, loaderIndex] : newLoadingTasks) {
        performLoadingTask(tile, loaderIndex);
    }

    onVisibleTilesChanged(currentPyramid, false, currentKeepZoomLevelOffset);
}

template <class L, class R> void Tiled2dMapSource<L, R>::reloadTiles() {
    clearPoseTileCache();
    outdatedTiles.clear();
    outdatedTiles.swap(currentTiles);
    retainedFallbackTiles.clear();
    readyTiles.clear();

    for (auto it = currentlyLoading.begin(); it != currentlyLoading.end(); ++it) {
        cancelLoad(it->first, it->second.loaderIndex);
    }
    currentlyLoading.clear();
    errorTiles.clear();

    lastVisibleTilesHash = -1;
    lastCameraInputHash = -1;
    onVisibleTilesChanged(currentPyramid, false, currentKeepZoomLevelOffset);
}
