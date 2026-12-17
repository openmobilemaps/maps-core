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

#include "CoordinateSystemFactory.h"
#include "CoordinatesUtil.h"
#include "DefaultTiled2dMap3dTileSelection.h"
#include "HashedTuple.h"
#include "PolygonCoord.h"
#include "Tiled2dMap3dTileSelection.h"
#include "Tiled2dMap3dTileSelectionHelpers.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "Tiled2dMapSource.h"
#include "TerrainHorizon.h"
#include "TerrainTileSlope.h"
#include "Vec2DHelper.h"
#include "Vec3DHelper.h"
#include "gpc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <queue>
#include <unordered_map>
#include <unordered_set>

template <class Source> class DisplacedTerrainTiled2dMap3dTileSelection final : public Tiled2dMap3dTileSelection<Source> {
  public:
    void onCameraChange(Source &source, const std::vector<float> &viewMatrix, const std::vector<float> &projectionMatrix,
                        const ::Vec3D &origin, float verticalFov, float horizontalFov, float width, float height,
                        float focusPointAltitude, const ::Coord &focusPointPosition, float zoom,
                        const std::optional<::Vec3D> &cameraPosition, ::MapCamera3dMode cameraMode) const override {
        auto &mapConfig = source.mapConfig;
        auto &layerConfig = source.layerConfig;
        auto &conversionHelper = source.conversionHelper;
        auto &zoomLevelInfosWithVirtual = source.zoomLevelInfosWithVirtual;
        auto &zoomLevelGeometryWithVirtual = source.zoomLevelGeometryWithVirtual;
        auto &zoomInfo = source.zoomInfo;
        auto &forceDrawPreviousLayers = source.forceDrawPreviousLayers;
        auto &layerSystemId = source.layerSystemId;
        auto &maskTileGeometryTileSelectionOptimizationEnabled = source.maskTileGeometryTileSelectionOptimizationEnabled;
        auto &topMostZoomLevel = source.topMostZoomLevel;
        auto &currentViewBounds = source.currentViewBounds;
        auto &currentZoomLevelIdentifier = source.currentZoomLevelIdentifier;
        auto &isPaused = source.isPaused;
        auto &isTileLoadingPaused = source.isTileLoadingPaused;
        auto &lastVisibleTilesHash = source.lastVisibleTilesHash;
        auto &lastCameraInputHash = source.lastCameraInputHash;
        auto &screenDensityPpi = source.screenDensityPpi;

        auto transformToView = [&source](const ::Coord &position, const std::vector<float> &matrix, const Vec3D &matrixOrigin) {
            return source.transformToView(position, matrix, matrixOrigin);
        };
        auto projectToScreen = [&source](const ::Vec3D &position, const std::vector<float> &matrix) {
            return source.projectToScreen(position, matrix);
        };
        auto get3dCullingElevationOffsetMin = [&source]() { return source.get3dCullingElevationOffsetMin(); };
        auto get3dCullingElevationOffsetMax = [&source]() { return source.get3dCullingElevationOffsetMax(); };
        auto get3dTileDetailSelector = [&source]() -> const Tiled2dMap3dTileDetailSelector & {
            return source.get3dTileDetailSelector();
        };

        if (isPaused || isTileLoadingPaused) {
            return;
        }

        if (width <= 0 || height <= 0) {
            return;
        }

        constexpr double pixelHashScale = 1.0;
        constexpr double cameraValueHashScale = 100.0;
        constexpr double coordinateHashScale = 1000000.0;
        constexpr double matrixHashScale = 10000.0;

        constexpr double numericEpsilon = 1e-9;
        constexpr double distanceEpsilon = 1e-6;
        constexpr double minimumDistanceMeters = 1.0;
        constexpr double minimumAspectRatio = 0.1;
        constexpr double minimumViewportPixels = 1.0;
        constexpr double minVerticalFovDegrees = 1.0;
        constexpr double maxVerticalFovDegrees = 140.0;
        constexpr double degreesToRadians = M_PI / 180.0;

        constexpr int maxInitialSeedTiles = 100;
        constexpr double wgs84MinLongitude = -180.0;
        constexpr double wgs84MaxLongitude = 180.0;
        constexpr double wgs84MinLatitude = -90.0;
        constexpr double wgs84MaxLatitude = 90.0;

        constexpr double nearCameraRadiusScale = 2.5;
        constexpr double minNearCameraRadiusMeters = 250.0;
        constexpr double maxNearCameraRadiusMeters = 20000.0;
        constexpr double priorityScale = 100000.0;
        constexpr int tilePixelSize = 256;
        constexpr int maxTessellationFactor = 4;
        constexpr double precisionSampleSize = 0.25;

        const bool includePrecisionMetricInVisibleTileHash = [&]() {
            if (!forceDrawPreviousLayers) {
                return false;
            }

            auto vectorLayerConfig = std::dynamic_pointer_cast<Tiled2dMapVectorLayerConfig>(layerConfig);
            return vectorLayerConfig && vectorLayerConfig->getCrossfadeDrawPreviousLayers();
        }();

        // A flat layer renders at sea level even when another layer supplies an elevated focus.
        if (!source.displacedTerrainTileSelectionEnabled) {
            focusPointAltitude = 0.0f;
        }
        // Compare against the last selected pose, not the previous tracking frame: slow
        // movement must accumulate. Rendering continues to use every camera update.
        const bool canReusePose = cameraMode == MapCamera3dMode::POSE && cameraPosition &&
            mapConfig.mapCoordinateSystem.identifier == CoordinateSystemIdentifiers::UnitSphere() &&
            viewMatrix.size() == 16 && projectionMatrix.size() == 16;
        // Slopes and height ranges come from the loaded DEM tiles; finer ones must reach the selection.
        // Coarser replacements do not: reselecting on them would alternate between two levels.
        const auto &terrainProvider = source.terrainElevationProvider;
        const uint64_t terrainRevision = terrainProvider && usesTerrainFootprintSource(source, cameraMode, cameraPosition)
                                             ? terrainProvider->getSelectionRevision()
                                             : 0;
        if (canReusePose && lastPoseSelection && lastCameraInputHash != size_t(-1)) {
            const auto &previous = *lastPoseSelection;
            constexpr double positionToleranceMeters = 0.5;
            const double minAxisDot = std::cos(0.25 * degreesToRadians);
            bool sameOrientation = true;
            // View-matrix rows are camera axes; compare forward and up to include roll.
            for (int row : {1, 2}) {
                const Vec3D current(viewMatrix[row], viewMatrix[row + 4], viewMatrix[row + 8]);
                const Vec3D before(previous.view[row], previous.view[row + 4], previous.view[row + 8]);
                const double lengths = Vec3DHelper::length(current) * Vec3DHelper::length(before);
                sameOrientation &= lengths > 0 && current * before >= minAxisDot * lengths;
            }
            bool sameProjection = true;
            for (size_t i = 0; i < projectionMatrix.size(); ++i) {
                // Depth-range changes must take effect immediately.
                const double tolerance = (i == 10 || i == 14) ? 0.0 : 0.001;
                sameProjection &= std::abs(projectionMatrix[i] - previous.projection[i]) <= tolerance;
            }
            if (width == previous.width && height == previous.height && sameOrientation && sameProjection &&
                std::abs(verticalFov - previous.verticalFov) <= 0.1 &&
                std::abs(horizontalFov - previous.horizontalFov) <= 0.1 &&
                std::abs(focusPointAltitude - previous.focusAltitude) <= positionToleranceMeters &&
                std::abs(zoom - previous.zoom) <= 0.01 * std::max(1.0f, std::abs(previous.zoom)) &&
                terrainRevision == previous.terrainRevision &&
                Vec3DHelper::distance(*cameraPosition + origin, previous.position) * 6378137.0 <= positionToleranceMeters) {
                return;
            }
        }
        // Skip the selection walk when the camera inputs are unchanged.
        {
            size_t cameraInputHash = 0;
            std::hash_combine(cameraInputHash, std::hash<::MapCamera3dMode>{}(cameraMode));
            std::hash_combine(cameraInputHash, std::hash<bool>{}(maskTileGeometryTileSelectionOptimizationEnabled));
            std::hash_combine(cameraInputHash, std::hash<uint64_t>{}(terrainRevision));
            std::hash_combine(cameraInputHash, quantizeHashValue(width, pixelHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(height, pixelHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(verticalFov, cameraValueHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(horizontalFov, cameraValueHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(zoom, cameraValueHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(focusPointAltitude, cameraValueHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(focusPointPosition.x, coordinateHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(focusPointPosition.y, coordinateHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(origin.x, coordinateHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(origin.y, coordinateHashScale));
            std::hash_combine(cameraInputHash, quantizeHashValue(origin.z, coordinateHashScale));
            if (cameraPosition.has_value()) {
                std::hash_combine(cameraInputHash, quantizeHashValue(cameraPosition->x, coordinateHashScale));
                std::hash_combine(cameraInputHash, quantizeHashValue(cameraPosition->y, coordinateHashScale));
                std::hash_combine(cameraInputHash, quantizeHashValue(cameraPosition->z, coordinateHashScale));
            }
            for (const auto &matrixValue : viewMatrix) {
                std::hash_combine(cameraInputHash, quantizeHashValue(matrixValue, matrixHashScale));
            }
            for (const auto &matrixValue : projectionMatrix) {
                std::hash_combine(cameraInputHash, quantizeHashValue(matrixValue, matrixHashScale));
            }
            if (cameraInputHash == lastCameraInputHash) {
                return;
            }
            lastCameraInputHash = cameraInputHash;
        }
        source.selectedTerrainRevision =
            terrainProvider && usesTerrainFootprintSource(source, cameraMode, cameraPosition) ? std::optional<uint64_t>(terrainRevision)
                                                                                                : std::nullopt;
        if (canReusePose) {
            lastPoseSelection = PoseSelection{*cameraPosition + origin, viewMatrix, projectionMatrix,
                                             width, height, verticalFov, horizontalFov, focusPointAltitude, zoom,
                                             terrainRevision};
        } else {
            lastPoseSelection.reset();
        }

        // Build a refinement pyramid for 3D raster terrain.
        struct CoveringTileCandidate {
            VisibleTileCandidate tile;
            bool fullyVisible;
        };

        std::vector<CoveringTileCandidate> candidates;
        bool validViewBounds = false;
        int maxLevel = 0;
        int minZoomLevelIndex = 0;

        for (int index = 0; index < zoomLevelInfosWithVirtual.size(); ++index) {
            const auto &level = zoomLevelInfosWithVirtual[index];
            if (level.numTilesX <= 0 || level.numTilesY <= 0) {
                continue;
            }
            if (level.numTilesX * level.numTilesY > maxInitialSeedTiles) {
                break;
            }
            for (int x = 0; x < level.numTilesX; x++) {
                for (int y = 0; y < level.numTilesY; y++) {
                    candidates.push_back({VisibleTileCandidate{x, y, index}, false});
                }
            }
            maxLevel = level.zoomLevelIdentifier;
            minZoomLevelIndex = index;
            break;
        }

        const bool shouldComputeCurrentViewBounds = zoomInfo.maskTile;
        gpc_polygon currentViewBoundsPolygon = {};
        if (shouldComputeCurrentViewBounds) {
            const int32_t wgs84System = CoordinateSystemIdentifiers::EPSG4326();
            gpc_set_polygon(
                {PolygonCoord(
                    {conversionHelper->convert(layerSystemId, Coord(wgs84System, wgs84MinLongitude, wgs84MaxLatitude, 0)),
                     conversionHelper->convert(layerSystemId, Coord(wgs84System, wgs84MaxLongitude, wgs84MaxLatitude, 0)),
                     conversionHelper->convert(layerSystemId, Coord(wgs84System, wgs84MaxLongitude, wgs84MinLatitude, 0)),
                     conversionHelper->convert(layerSystemId, Coord(wgs84System, wgs84MinLongitude, wgs84MinLatitude, 0)),
                     conversionHelper->convert(layerSystemId, Coord(wgs84System, wgs84MinLongitude, wgs84MaxLatitude, 0))},
                    {})},
                &currentViewBoundsPolygon);
        }
        const bool optimizeMaskTileGeometrySelection =
            maskTileGeometryTileSelectionOptimizationEnabled && shouldComputeCurrentViewBounds;
        std::vector<RectCoord> rejectedViewRects;
        auto clipCandidateFromViewBounds = [&](const Coord &topLeft, const Coord &topRight, const Coord &bottomRight,
                                               const Coord &bottomLeft) {
            if (!shouldComputeCurrentViewBounds) {
                return;
            }

            if (optimizeMaskTileGeometrySelection) {
                rejectedViewRects.emplace_back(
                    Coord(topLeft.systemIdentifier, std::min({topLeft.x, topRight.x, bottomRight.x, bottomLeft.x}),
                          std::min({topLeft.y, topRight.y, bottomRight.y, bottomLeft.y}), 0.0),
                    Coord(topLeft.systemIdentifier, std::max({topLeft.x, topRight.x, bottomRight.x, bottomLeft.x}),
                          std::max({topLeft.y, topRight.y, bottomRight.y, bottomLeft.y}), 0.0));
            }

            gpc_polygon currentTilePolygon = {};
            gpc_set_polygon({PolygonCoord({topLeft, topRight, bottomRight, bottomLeft, topLeft}, {})}, &currentTilePolygon);
            gpc_polygon_clip(GPC_DIFF, &currentViewBoundsPolygon, &currentTilePolygon, &currentViewBoundsPolygon);
            gpc_free_polygon(&currentTilePolygon);
        };
        auto candidateIntersectsViewBoundsMask = [&](const RectCoord &candidateRect) {
            if (!optimizeMaskTileGeometrySelection) {
                return true;
            }

            return !coordsutil::checkRectCoordFullyCoveredByNonOverlappingRects2d(candidateRect, rejectedViewRects);
        };

        size_t visibleTileHash = minZoomLevelIndex;
        std::vector<std::pair<VisibleTileCandidate, PrioritizedTiled2dMapTileInfo>> visibleTilesVec;
        // Terrain pose leaves whose parent level would be precise enough for their own footprint.
        std::unordered_set<VisibleTileCandidate> coarsenableLeaves;

        auto maxLevelAvailable = zoomLevelInfosWithVirtual.size() - 1;

        const bool isPoseCameraActive = cameraMode == ::MapCamera3dMode::POSE && cameraPosition.has_value();
        const bool isFlatPose = isPoseCameraActive && !source.displacedTerrainTileSelectionEnabled;
        // Pixels across one source tile and the source texels each screen pixel should get. A
        // terrain pose sizes tiles from these; a flat pose keeps its viewport-relative rule.
        // The zoom level scale factor declares the tile size relative to 512 px (a style derives
        // it as 512 / tileSize), so a factor of 2 means 256 px tiles. Below 1 it asks for less detail.
        const double poseTilePixels =
            zoomInfo.zoomLevelScaleFactor > 0.0f ? 512.0 / zoomInfo.zoomLevelScaleFactor : 512.0;
        const double poseTexelsPerPixel = source.get3dPoseTexelsPerPixel();
        const bool isOrbitCameraActive = cameraMode == ::MapCamera3dMode::ORBIT && cameraPosition.has_value();
        // A displaced terrain orbit sizes its tiles like a terrain pose: from the projected footprint of
        // each tile at its real distance and heights. EPSG:4326 layers keep the zoom-derived rule below,
        // and the eye altitude is only known on the globe.
        const bool isTerrainFootprintOrbit = isOrbitCameraActive && source.displacedTerrainTileSelectionEnabled &&
                                             layerSystemId != CoordinateSystemIdentifiers::EPSG4326() &&
                                             mapConfig.mapCoordinateSystem.identifier == CoordinateSystemIdentifiers::UnitSphere();
        const bool usesFootprintLod = (isPoseCameraActive && !isFlatPose) || isTerrainFootprintOrbit;
        // A terrain pose or orbit reads slopes and height ranges of the loaded DEM tiles.
        const bool useTerrainSlopes = usesFootprintLod && terrainProvider != nullptr;
        // About 2.5 kB per tile: bound the cache while the eye roams within one DEM revision.
        constexpr size_t maxSlopeCacheEntries = 4096;
        // Revisions count per provider, so a switch to another DEM provider invalidates too.
        if (slopeCacheRevision != terrainRevision || slopeCacheProvider != terrainProvider.get() ||
            slopeCache.size() > maxSlopeCacheEntries) {
            slopeCache.clear();
            maxHeightCache.clear();
            slopeCacheRevision = terrainRevision;
            slopeCacheProvider = terrainProvider.get();
        }
        auto slopeFor = [&](const VisibleTileCandidate &candidate, const RectCoord &bounds,
                            double groundMetersPerLayerUnit) -> const std::optional<TerrainTileSlope> & {
            const uint64_t key = (uint64_t(candidate.levelIndex) << 56) ^ (uint64_t(uint32_t(candidate.x)) << 28) ^
                                 uint64_t(uint32_t(candidate.y));
            auto it = slopeCache.find(key);
            if (it == slopeCache.end()) {
                it = slopeCache.emplace(key, TerrainTileSlope::sample(*terrainProvider, bounds, groundMetersPerLayerUnit)).first;
            }
            return it->second;
        };
        // Highest DEM texel under a candidate tile, from the DEM tile's block maxima.
        auto tileMaxHeight = [&](const VisibleTileCandidate &candidate, const RectCoord &bounds) -> std::optional<double> {
            if (!terrainProvider) return std::nullopt;
            const uint64_t key = (uint64_t(candidate.levelIndex) << 56) ^ (uint64_t(uint32_t(candidate.x)) << 28) ^
                                 uint64_t(uint32_t(candidate.y));
            auto it = maxHeightCache.find(key);
            if (it == maxHeightCache.end()) {
                it = maxHeightCache.emplace(key, TerrainHorizon::maxHeight(*terrainProvider, bounds)).first;
            }
            return it->second;
        };
        auto focusPointInLayerCoords = conversionHelper->convert(layerSystemId, focusPointPosition);
        auto lodOriginInLayerCoords = focusPointInLayerCoords;
        auto cameraGroundInLayerCoords = focusPointInLayerCoords;
        const auto focusPointView = transformToView(
            Coord(layerSystemId, focusPointInLayerCoords.x, focusPointInLayerCoords.y, focusPointAltitude), viewMatrix, origin);
        // Ground-distance LOD around the eye. Orbit layers in EPSG:4326 (such as a hillshade draped over the
        // terrain) need it too: the view-space fallback measures in degrees and stops at the root tile.
        // Terrain poses keep the view-space path for those layers; their footprint LOD drops near ground.
        const bool nearCameraRadiusEnabled = layerSystemId != CoordinateSystemIdentifiers::EPSG4326() || isOrbitCameraActive;

        auto earthCenterView = transformToView(Coord(CoordinateSystemIdentifiers::UnitSphere(), 0, 0, 0), viewMatrix, origin);
        const double cullingElevationOffsetMin = get3dCullingElevationOffsetMin();
        const double cullingElevationOffsetMax = get3dCullingElevationOffsetMax();
        const double zMin = focusPointAltitude + cullingElevationOffsetMin;
        const double zMax = focusPointAltitude + cullingElevationOffsetMax;

        auto scaleZoom = [&](double scale) { return std::log2(std::max(scale, numericEpsilon)); };

        // Start from the center tile level, then bias each candidate by camera distance and pitch.
        // Foreground terrain gets more detail before flooring to an index.
        auto desiredContinuousLevelForTile = [&](double requestedCenterLevel, double distanceToTile2D, double distanceToTileZ,
                                                 double distanceToCenter3D, double cameraVerticalFov) {
            constexpr double maxMercatorHorizonAngle = 89.25;
            constexpr double maxZoomLevelsOnScreen = 9.314;
            constexpr double minPerspectiveCosine = 0.5;
            constexpr double minPitchCosine = 0.01;

            const double clampedVerticalFov = std::clamp(cameraVerticalFov, minVerticalFovDegrees, maxVerticalFovDegrees);
            const double fovRadians = clampedVerticalFov * degreesToRadians;
            const double pitchTileLoadingBehavior =
                2.0 * ((maxZoomLevelsOnScreen - 1.0) /
                           scaleZoom(std::cos((maxMercatorHorizonAngle - clampedVerticalFov) * degreesToRadians) /
                                     std::cos(maxMercatorHorizonAngle * degreesToRadians)) -
                       1.0);

            distanceToTile2D = std::max(0.0, distanceToTile2D);
            distanceToTileZ = std::max(distanceEpsilon, distanceToTileZ);
            distanceToCenter3D = std::max(distanceToTileZ, distanceToCenter3D);
            const double distanceToTile3D = std::max(distanceEpsilon, std::hypot(distanceToTile2D, distanceToTileZ));

            const double thisTilePitch = std::atan(distanceToTile2D / distanceToTileZ);

            double desiredLevel = requestedCenterLevel;
            desiredLevel +=
                scaleZoom(distanceToCenter3D / distanceToTile3D / std::max(minPerspectiveCosine, std::cos(fovRadians / 2.0)));
            desiredLevel += pitchTileLoadingBehavior * scaleZoom(std::max(minPitchCosine, std::cos(thisTilePitch))) / 2.0;
            return desiredLevel;
        };

        auto poseLodReferenceDistanceMeters = [&](double cameraAltitudeMeters, double verticalFov,
                                                  double unconstrainedDistanceMeters) {
            constexpr double baseRadiusFovScale = 1.25;
            constexpr double baseRadiusFloorMeters = 3000.0;
            constexpr double flatViewStartAltitudeRatio = 1.5;
            constexpr double flatViewBlendAltitudeRange = 6.0;
            constexpr double flatViewRadiusAltitudeScale = 2.0;
            constexpr double flatViewRadiusFloorMeters = 4500.0;

            const double clampedAltitude = std::max(minimumDistanceMeters, cameraAltitudeMeters);
            const double fovRadians = std::clamp(verticalFov, minVerticalFovDegrees, maxVerticalFovDegrees) * degreesToRadians;
            const double baseRadiusCapMeters = std::max(clampedAltitude, baseRadiusFloorMeters);
            const double baseRadiusMeters =
                std::clamp(clampedAltitude * std::tan(fovRadians / 2.0) * baseRadiusFovScale, clampedAltitude, baseRadiusCapMeters);
            const double flatness = std::clamp((unconstrainedDistanceMeters / clampedAltitude - flatViewStartAltitudeRatio) /
                                                   flatViewBlendAltitudeRange,
                                               0.0, 1.0);
            const double flatViewRadiusMeters =
                std::min(clampedAltitude * flatViewRadiusAltitudeScale, std::max(clampedAltitude, flatViewRadiusFloorMeters));
            const double fullQualityRadiusMeters = baseRadiusMeters + (flatViewRadiusMeters - baseRadiusMeters) * flatness;
            return std::clamp(unconstrainedDistanceMeters, clampedAltitude, fullQualityRadiusMeters);
        };

        auto orbitLodReferenceDistanceMeters = [&](double cameraAltitudeMeters) {
            constexpr double radiusAltitudeScale = 2.0;
            constexpr double radiusFloorMeters = 4500.0;
            const double clampedAltitude = std::max(minimumDistanceMeters, cameraAltitudeMeters);
            return std::min(clampedAltitude * radiusAltitudeScale, std::max(clampedAltitude, radiusFloorMeters));
        };

        auto poseDistanceLodPenalty = [&](double distanceToTileMeters, double fullQualityRadiusMeters) {
            const double radius = std::max(1.0, fullQualityRadiusMeters);
            return scaleZoom(std::max(1.0, distanceToTileMeters / radius));
        };

        auto makeCandidateBounds = [&](const VisibleTileCandidate &candidate) {
            const auto &levelGeometry = zoomLevelGeometryWithVirtual.at(candidate.levelIndex);
            const double tileWidthAdj = levelGeometry.tileWidthAdj;
            const double tileHeightAdj = levelGeometry.tileHeightAdj;
            const double boundsLeft = levelGeometry.boundsLeft;
            const double boundsTop = levelGeometry.boundsTop;

            const Coord topLeft(layerSystemId, candidate.x * tileWidthAdj + boundsLeft, candidate.y * tileHeightAdj + boundsTop,
                                zMax);
            const Coord bottomRight(layerSystemId, topLeft.x + tileWidthAdj, topLeft.y + tileHeightAdj, zMin);

            return RectCoord(topLeft, bottomRight);
        };
        auto precisionMetricForTile = [&](const RectCoord &tileBounds) {
            const double minX = std::min(tileBounds.topLeft.x, tileBounds.bottomRight.x);
            const double maxX = std::max(tileBounds.topLeft.x, tileBounds.bottomRight.x);
            const double minY = std::min(tileBounds.topLeft.y, tileBounds.bottomRight.y);
            const double maxY = std::max(tileBounds.topLeft.y, tileBounds.bottomRight.y);
            const double tileWidth = maxX - minX;
            const double tileHeight = maxY - minY;
            if (tileWidth <= 0.0 || tileHeight <= 0.0) {
                return 1.0;
            }

            const Coord focusPointClampedToTile(
                layerSystemId, std::clamp(focusPointInLayerCoords.x, minX, maxX),
                std::clamp(focusPointInLayerCoords.y, minY, maxY), focusPointAltitude);
            const Coord tileCenter(layerSystemId, (minX + maxX) * 0.5, (minY + maxY) * 0.5, focusPointAltitude);
            const bool toRight = focusPointClampedToTile.x < tileCenter.x;
            const bool toTop = focusPointClampedToTile.y < tileCenter.y;

            const Coord sampleX(layerSystemId,
                                focusPointClampedToTile.x + (toRight ? tileWidth : -tileWidth) * precisionSampleSize,
                                focusPointClampedToTile.y, focusPointClampedToTile.z);
            const Coord sampleY(layerSystemId, focusPointClampedToTile.x,
                                focusPointClampedToTile.y + (toTop ? -tileHeight : tileHeight) * precisionSampleSize,
                                focusPointClampedToTile.z);

            const auto focusPointScreen = projectToScreen(transformToView(focusPointClampedToTile, viewMatrix, origin), projectionMatrix);
            const auto sampleXScreen = projectToScreen(transformToView(sampleX, viewMatrix, origin), projectionMatrix);
            const auto sampleYScreen = projectToScreen(transformToView(sampleY, viewMatrix, origin), projectionMatrix);

            const Vec2D focusPointScreenPx(focusPointScreen.x * (width / 2.0), focusPointScreen.y * (height / 2.0));
            const Vec2D sampleXScreenPx(sampleXScreen.x * (width / 2.0), sampleXScreen.y * (height / 2.0));
            const Vec2D sampleYScreenPx(sampleYScreen.x * (width / 2.0), sampleYScreen.y * (height / 2.0));

            const double xLengthPx = Vec2DHelper::distance(focusPointScreenPx, sampleXScreenPx);
            const double yLengthPx = Vec2DHelper::distance(focusPointScreenPx, sampleYScreenPx);
            const double maxLength = precisionSampleSize * (std::min(width, height) * 0.5 / zoomInfo.zoomLevelScaleFactor);
            return maxLength > 0.0 ? std::min(xLengthPx, yLengthPx) / maxLength : 1.0;
        };

        // Convert the camera ground scale to a continuous tile level.
        // Each pixel is assumed to be 0.28mm – https://gis.stackexchange.com/a/315989
        const float screenScaleFactor = zoomInfo.adaptScaleToScreen ? screenDensityPpi / (0.0254 / 0.00028) : 1.0;
        auto requestedLevelForZoom = [&](double selectionZoom) {
            double requestedLevel = static_cast<double>(maxLevelAvailable);
            for (int index = 0; index < static_cast<int>(zoomLevelInfosWithVirtual.size()); ++index) {
                const double levelZoom = zoomInfo.zoomLevelScaleFactor * screenScaleFactor * zoomLevelInfosWithVirtual[index].zoom;
                // Keep the requested level continuous beyond the source pyramid so per-tile
                // perspective penalties apply before the final source-level limit.
                if (selectionZoom >= levelZoom || index == static_cast<int>(zoomLevelInfosWithVirtual.size()) - 1) {
                    requestedLevel = static_cast<double>(std::max(index - 1, 0));
                    if (index > 0) {
                        const double previousLevelZoom =
                            zoomInfo.zoomLevelScaleFactor * screenScaleFactor * zoomLevelInfosWithVirtual[index - 1].zoom;
                        const double zoomRatio = previousLevelZoom / std::max(levelZoom, numericEpsilon);
                        const double zoomProgress = std::log2(previousLevelZoom / std::max(selectionZoom, numericEpsilon)) /
                                                    std::max(std::log2(std::max(zoomRatio, 1.0 + distanceEpsilon)), numericEpsilon);
                        requestedLevel = std::max(0.0, static_cast<double>(index - 1) + zoomProgress);
                    }
                    break;
                }
            }

            // Pose zoom comes from projected camera geometry; orbit retains its source-ceiling policy.
            return isPoseCameraActive ? requestedLevel
                                      : std::clamp(requestedLevel, 0.0, static_cast<double>(maxLevelAvailable));
        };
        double requestedCenterLevel = requestedLevelForZoom(zoom);

        double cameraAltitudeMeters = std::max(minimumDistanceMeters, static_cast<double>(focusPointAltitude));
        if (cameraPosition.has_value() && mapConfig.mapCoordinateSystem.identifier == CoordinateSystemIdentifiers::UnitSphere()) {
            const double unitSphereRadiusMeters =
                1.0 / CoordinateSystemIdentifiers::unitToMeterFactor(CoordinateSystemIdentifiers::UnitSphere());
            const auto cameraWorld = *cameraPosition + origin;
            cameraAltitudeMeters =
                std::max(minimumDistanceMeters, (Vec3DHelper::length(cameraWorld) - 1.0) * unitSphereRadiusMeters);
            if (isPoseCameraActive || isOrbitCameraActive) {
                // The culling exception follows the eye's footprint, which differs from the orbit focus at high pitch.
                const auto cameraSurface = Vec3DHelper::normalize(cameraWorld);
                double phi = std::atan2(cameraSurface.z, -cameraSurface.x);
                if (phi >= 0.0) {
                    phi -= 2.0 * M_PI;
                }
                const double theta = -std::acos(std::clamp(cameraSurface.y, -1.0, 1.0));
                const Coord cameraSurfaceWgs84 = conversionHelper->convert(
                    CoordinateSystemIdentifiers::EPSG4326(), Coord(CoordinateSystemIdentifiers::UnitSphere(), phi, theta, 0.0));
                cameraGroundInLayerCoords = conversionHelper->convert(layerSystemId, cameraSurfaceWgs84);
                // The LOD follows the eye for both camera modes: an orbit camera close to the
                // terrain sees the tiles under it many times larger than the focus.
                lodOriginInLayerCoords = cameraGroundInLayerCoords;
            }
        }
        double layerMetersPerUnit = 1.0 / CoordinateSystemIdentifiers::unitToMeterFactor(layerSystemId);
        const double layerUnitsPerMeter = 1.0 / layerMetersPerUnit;

        // Web mercator shrinks ground distances by cos(latitude): one mercator unit covers less ground
        // towards the poles, and a tile of the same level holds correspondingly more detail per ground meter.
        const bool layerIsWebMercator = layerSystemId == CoordinateSystemIdentifiers::EPSG3857();
        double webMercatorEarthRadiusMeters = 1.0;
        if (layerIsWebMercator) {
            const auto &mercatorBounds = CoordinateSystemFactory::getEpsg3857System().bounds;
            webMercatorEarthRadiusMeters = std::abs(mercatorBounds.bottomRight.x - mercatorBounds.topLeft.x) / (2.0 * M_PI);
        }
        // Ground meters per layer unit relative to the equator at a given layer y; 1.0 for non-mercator layers.
        auto mercatorGroundScale = [&](double layerY) {
            if (!layerIsWebMercator) {
                return 1.0;
            }
            constexpr double minLatitudeCosine = 0.01;
            const double latitudeRadians = 2.0 * std::atan(std::exp(layerY / webMercatorEarthRadiusMeters)) - M_PI / 2.0;
            return std::max(std::cos(latitudeRadians), minLatitudeCosine);
        };
        const double cameraGroundScale = mercatorGroundScale(cameraGroundInLayerCoords.y);
        // EPSG:4326 measures longitude in equatorial degrees: shrink x by cos(latitude) at the eye so
        // the near-camera distances below are ground distances east and west too.
        const double longitudeGroundScale =
            layerSystemId == CoordinateSystemIdentifiers::EPSG4326()
                ? std::max(std::cos(std::clamp(cameraGroundInLayerCoords.y, -90.0, 90.0) * degreesToRadians), 0.01)
                : 1.0;
        // Like coordsutil::closestDistanceToRectCoord2d, including the wrap across the antimeridian.
        auto closestGroundDistanceLayerUnits = [&](double x, double y, const RectCoord &rect) {
            if (longitudeGroundScale == 1.0) return coordsutil::closestDistanceToRectCoord2d(x, y, rect);
            const auto normalized = coordsutil::normalizeRectCoord(rect);
            const double dy = std::clamp(y, normalized.topLeft.y, normalized.bottomRight.y) - y;
            double distance = std::numeric_limits<double>::infinity();
            for (const double sampleX : {x - 360.0, x, x + 360.0}) {
                const double dx = (std::clamp(sampleX, normalized.topLeft.x, normalized.bottomRight.x) - sampleX) * longitudeGroundScale;
                distance = std::min(distance, std::hypot(dx, dy));
            }
            return distance;
        };
        // Orbit perspective from the real geometry: the eye's height above the terrain under it
        // (the camera reports that terrain as the focus altitude) and its distance to the focus.
        const double orbitEyeHeightMeters =
            std::max(minimumDistanceMeters, cameraAltitudeMeters - static_cast<double>(focusPointAltitude));
        const double orbitEyeFocusDistanceMeters = [&]() {
            const double groundMeters = std::hypot(cameraGroundInLayerCoords.x - focusPointInLayerCoords.x,
                                                   cameraGroundInLayerCoords.y - focusPointInLayerCoords.y) *
                                        layerMetersPerUnit * cameraGroundScale;
            return std::max(minimumDistanceMeters, std::hypot(groundMeters, orbitEyeHeightMeters));
        }();
        if (isOrbitCameraActive && nearCameraRadiusEnabled && orbitEyeHeightMeters < minNearCameraRadiusMeters) {
            // Near the ground, terrain clearance can move the eye back without changing the requested zoom.
            // Anchor center detail to that actual distance; the per-tile perspective boost
            // below still restores fine detail near the eye instead of refining the whole view.
            // Higher orbit views retain their established zoom-driven detail policy.
            // Flat orbit views can narrow below one degree while their eye stays far away.
            // Use the published FOV directly so that compensation preserves their detail too.
            const double horizontalFovRadians = static_cast<double>(horizontalFov) * degreesToRadians;
            const double geometricZoom = 2.0 * std::tan(horizontalFovRadians / 2.0) * orbitEyeFocusDistanceMeters *
                                         (screenDensityPpi / 0.0254) / width;
            requestedCenterLevel = requestedLevelForZoom(std::max(static_cast<double>(zoom), geometricZoom));
        }
        // The near-camera radius follows the eye's height above terrain for orbit views.
        const double nearCameraHeightMeters = isOrbitCameraActive ? orbitEyeHeightMeters : cameraAltitudeMeters;
        const double nearCameraRadiusMeters =
            std::clamp(nearCameraHeightMeters *
                           std::tan(std::clamp(static_cast<double>(verticalFov), minVerticalFovDegrees, maxVerticalFovDegrees) *
                                    degreesToRadians / 2.0) *
                           nearCameraRadiusScale,
                       minNearCameraRadiusMeters, maxNearCameraRadiusMeters);
        const double nearCameraRadiusLayerUnits = nearCameraRadiusMeters * layerUnitsPerMeter / cameraGroundScale;
        double poseCenterDistanceMeters = cameraAltitudeMeters;
        if (isPoseCameraActive) {
            // Invert getPoseDerivedZoom() and cap the center distance used for LOD.
            const double pixelsPerMeter = screenDensityPpi / 0.0254;
            const double aspect =
                height != 0.0f ? std::max(minimumAspectRatio, static_cast<double>(width) / static_cast<double>(height)) : 1.0;
            const double verticalFovRadians =
                std::clamp(static_cast<double>(verticalFov), minVerticalFovDegrees, maxVerticalFovDegrees) * degreesToRadians;
            const double horizontalFovRadians = 2.0 * std::atan(std::tan(verticalFovRadians / 2.0) * aspect);
            const double unconstrainedPoseCenterDistanceMeters = std::max(
                cameraAltitudeMeters, static_cast<double>(zoom) * std::max(minimumViewportPixels, static_cast<double>(width)) /
                                          std::max(pixelsPerMeter, numericEpsilon) /
                                          std::max(2.0 * std::tan(horizontalFovRadians / 2.0), numericEpsilon));
            poseCenterDistanceMeters =
                poseLodReferenceDistanceMeters(cameraAltitudeMeters, verticalFov, unconstrainedPoseCenterDistanceMeters);

            // Lift the base level by the same ratio, otherwise near foreground tiles are too coarse.
            const double centerLevelBoost = std::log2(
                std::max(1.0, unconstrainedPoseCenterDistanceMeters / std::max(minimumDistanceMeters, poseCenterDistanceMeters)));
            requestedCenterLevel += centerLevelBoost;
        }

        // Use the previous selection, not download readiness, to stabilize LOD boundaries.
        // Parent entries already describe every previously refined branch of the pyramid.
        std::unordered_set<Tiled2dMapTileInfo> previousLeaves;
        std::unordered_set<Tiled2dMapTileInfo> previousParents;
        if (isPoseCameraActive || isTerrainFootprintOrbit) {
            for (const auto &layer : source.currentPyramid) {
                auto &previous = layer.targetZoomLevelOffset == 0 ? previousLeaves : previousParents;
                for (const auto &tile : layer.visibleTiles) previous.insert(tile.tileInfo);
            }
        }

        // deadBandOverride > 0 replaces the tile's own parent/leaf hysteresis factor.
        auto desiredLevelIndexForTile = [&](const VisibleTileCandidate &candidate, const RectCoord &tileBounds,
                                            const Vec3D &tileCenterView, double deadBandOverride = 0.0) {
            const double cameraVerticalFov =
                std::clamp(static_cast<double>(verticalFov), minVerticalFovDegrees, maxVerticalFovDegrees);
            double distanceToCenter3D = std::max(distanceEpsilon, Vec3DHelper::length(focusPointView));
            double distanceToTile2D = std::hypot(tileCenterView.x - focusPointView.x, tileCenterView.y - focusPointView.y);
            double distanceToTileZ = std::max(distanceEpsilon, std::abs(focusPointView.z));
            double groundDistanceLodPenalty = 0.0;
            double mercatorLevelOffset = 0.0;

            if ((isPoseCameraActive || isOrbitCameraActive) && nearCameraRadiusEnabled) {
                // View-space depth is weak for terrain LOD; use closest ground distance instead.
                distanceToTile2D =
                    closestGroundDistanceLayerUnits(lodOriginInLayerCoords.x, lodOriginInLayerCoords.y, tileBounds) *
                    layerMetersPerUnit;

                // Evaluate the mercator scale at the tile point closest to the LOD origin: the distance
                // becomes true ground meters, and the level drops where tiles hold more detail per meter.
                const double closestYToOrigin =
                    std::clamp(lodOriginInLayerCoords.y, std::min(tileBounds.topLeft.y, tileBounds.bottomRight.y),
                               std::max(tileBounds.topLeft.y, tileBounds.bottomRight.y));
                const double groundScale = mercatorGroundScale(closestYToOrigin);
                distanceToTile2D *= groundScale;
                mercatorLevelOffset = scaleZoom(groundScale);

                if (isPoseCameraActive || isTerrainFootprintOrbit) {
                    // Pose and terrain orbit detail follows the projected tile footprint independently
                    // of the map zoom. Looking up must not discard nearby detail.
                    // Without DEM data this is the eye's clearance above the focus terrain (a pose
                    // reports the ground under the eye, an orbit the ground at its focus); tiles
                    // above the eye only get finer than needed.
                    double heightAboveTile = std::max(0.0, cameraAltitudeMeters - double(focusPointAltitude));
                    // Height gap that gives the steepest view of the tile's ground: its lowest point
                    // below the eye or its highest point above it.
                    double grazingHeight = heightAboveTile;
                    double slopeFactor = 1.0;
                    std::optional<double> texelCompression;
                    // 1 on a plane, towards 0 on bent ground.
                    double flatness = 0.0;
                    if (useTerrainSlopes) {
                        const double groundMetersPerLayerUnit = layerMetersPerUnit * groundScale;
                        if (const auto &slope = slopeFor(candidate, tileBounds, groundMetersPerLayerUnit)) {
                            // The tile's real heights replace the clearance under the eye.
                            heightAboveTile = std::max({0.0, cameraAltitudeMeters - slope->maxHeight, slope->minHeight - cameraAltitudeMeters});
                            grazingHeight = std::max({0.0, cameraAltitudeMeters - slope->minHeight, slope->maxHeight - cameraAltitudeMeters});
                            // Slopes facing the eye stretch the draped texels; they need finer tiles.
                            constexpr double minimumSlopeFactor = 1.0 / 8.0;
                            constexpr double slopeTolerance = 0.1;
                            slopeFactor = slope->texelSizeFactor(lodOriginInLayerCoords.x, lodOriginInLayerCoords.y,
                                                                 cameraAltitudeMeters, groundMetersPerLayerUnit, minimumSlopeFactor,
                                                                 slopeTolerance);
                            // The nearest quarter of cells by compression: most of the tile's near part
                            // is at least this compressed along the view ray.
                            constexpr double nearRangeFactor = 1.5;
                            constexpr double compressionQuantile = 0.25;
                            texelCompression = slope->nearCompression(lodOriginInLayerCoords.x, lodOriginInLayerCoords.y, cameraAltitudeMeters,
                                                                      groundMetersPerLayerUnit, nearRangeFactor, compressionQuantile);
                            // Gradient spread at which the ground counts as half flat.
                            constexpr double halfFlatGradientSpread = 0.1;
                            const double spread = slope->gradientSpread() / halfFlatGradientSpread;
                            flatness = 1.0 / (1.0 + spread * spread);
                        }
                    }
                    const double distanceToTile = std::max(minimumDistanceMeters, std::hypot(distanceToTile2D, heightAboveTile));
                    const double metersPerPixel =
                        2.0 * distanceToTile * std::tan(cameraVerticalFov * degreesToRadians / 2.0) / height;

                    // Keep less detail behind the eye for turning, as before.
                    constexpr double poseAzimuthLodPenalty = 4.0;
                    const double horizontal = std::hypot(tileCenterView.x, tileCenterView.z);
                    const double forwardCos = horizontal > distanceEpsilon ? -tileCenterView.z / horizontal : 1.0;
                    const double behindness = std::clamp((1.0 - forwardCos) * 0.5, 0.0, 1.0);
                    const double distance3D = std::hypot(horizontal, tileCenterView.y);
                    const double horizontality = distance3D > distanceEpsilon ? horizontal / distance3D : 0.0;
                    const double azimuthPenalty = distanceToTile2D > distanceEpsilon
                        ? poseAzimuthLodPenalty * behindness * behindness * horizontality * horizontality : 0.0;
                    const double tilePixels = isFlatPose ? std::min(width, height) * 0.5 / zoomInfo.zoomLevelScaleFactor
                                                         : poseTilePixels / poseTexelsPerPixel;
                    // Ground seen at a grazing angle is compressed along the view ray by
                    // sin(grazing): a tile sized for one texel per pixel across the ray holds
                    // 1/sin(grazing) texels per pixel along it. Beyond a large compression the
                    // mipmaps blur that detail away anyway, so the tiles coarsen by the excess
                    // factor; renders show no visible loss up to 64x. The angle is the
                    // steepest the tile can show: its closest point at its largest height gap to the
                    // eye, so a tile whose terrain reaches the eye height is not treated as grazing.
                    // Tiles with slopes facing the eye keep the slope rule.
                    double compressionRelief = 1.0;
                    if (!isFlatPose) {
                        const double grazingDistance = std::max(minimumDistanceMeters, std::hypot(distanceToTile2D, grazingHeight));
                        const double grazingSin = std::clamp(grazingHeight / grazingDistance, 1e-4, 1.0);
                        // Flat ground at a grazing angle accepts more blur: the compression limit drops
                        // to its 0.75th power.
                        constexpr double poseMaxTexelCompression = 64.0;
                        const double maxCompression = std::pow(poseMaxTexelCompression, 1.0 - 0.25 * flatness);
                        // Without DEM cells, flat ground at the tile's largest height gap to the eye.
                        const double compression = texelCompression.value_or(slopeFactor >= 1.0 ? 1.0 / grazingSin : 1.0);
                        compressionRelief = std::max(1.0, compression / maxCompression);
                    }
                    double maxTileWidthMeters =
                        metersPerPixel * tilePixels * slopeFactor * compressionRelief * std::exp2(azimuthPenalty);
                    const auto &level = zoomLevelInfosWithVirtual[candidate.levelIndex];
                    const Tiled2dMapTileInfo tile(tileBounds, candidate.x, candidate.y, 0, level.zoomLevelIdentifier, level.zoom);
                    // A 10% dead band prevents AR calibration/pose jitter from alternating
                    // between a parent and its children. New regions retain the original threshold.
                    if (deadBandOverride > 0.0) maxTileWidthMeters *= deadBandOverride;
                    else if (previousParents.count(tile)) maxTileWidthMeters *= 0.9;
                    else if (previousLeaves.count(tile)) maxTileWidthMeters *= 1.1;
                    int desiredLevelIndex = static_cast<int>(maxLevelAvailable);
                    for (int index = 0; index < zoomLevelGeometryWithVirtual.size(); ++index) {
                        const auto &geometry = zoomLevelGeometryWithVirtual[index];
                        const double tileWidthMeters = std::max(std::abs(geometry.tileWidthAdj), std::abs(geometry.tileHeightAdj)) *
                                                       layerMetersPerUnit * groundScale;
                        if (tileWidthMeters <= maxTileWidthMeters) {
                            desiredLevelIndex = index;
                            break;
                        }
                    }
                    return desiredLevelIndex;
                }

                distanceToTileZ = std::max(distanceEpsilon, isPoseCameraActive ? cameraAltitudeMeters : orbitEyeHeightMeters);
                const double lodReferenceDistanceMeters =
                    isPoseCameraActive ? poseCenterDistanceMeters : orbitLodReferenceDistanceMeters(orbitEyeFocusDistanceMeters);
                distanceToCenter3D = std::max(distanceToTileZ, isPoseCameraActive ? lodReferenceDistanceMeters : orbitEyeFocusDistanceMeters);
                groundDistanceLodPenalty = poseDistanceLodPenalty(distanceToTile2D, lodReferenceDistanceMeters);

                if (isPoseCameraActive || isOrbitCameraActive) {
                    // Reduce detail for side/back tiles kept alive only for turning. Weighted by how
                    // horizontal the tile direction is: tiles (almost) straight below the camera have
                    // no meaningful azimuth and must keep full detail when looking towards the horizon.
                    // The orbit eye close to the terrain needs this as much as a pose: without it the
                    // full ring around the eye loads at the finest level.
                    constexpr double poseAzimuthLodPenalty = 4.0;
                    const double horizontal = std::hypot(tileCenterView.x, tileCenterView.z);
                    const double forwardCos = horizontal > distanceEpsilon ? -tileCenterView.z / horizontal : 1.0;
                    const double behindness = std::clamp((1.0 - forwardCos) * 0.5, 0.0, 1.0);
                    const double distance3D = std::hypot(horizontal, tileCenterView.y);
                    const double horizontality = distance3D > distanceEpsilon ? horizontal / distance3D : 0.0;
                    groundDistanceLodPenalty += poseAzimuthLodPenalty * behindness * behindness * horizontality * horizontality;
                }
            }

            const double desiredLevel = desiredContinuousLevelForTile(requestedCenterLevel, distanceToTile2D, distanceToTileZ,
                                                                      distanceToCenter3D, cameraVerticalFov) -
                                        groundDistanceLodPenalty + mercatorLevelOffset;
            return std::clamp(static_cast<int>(std::floor(desiredLevel)), 0, static_cast<int>(maxLevelAvailable));
        };

        enum class TileFrustumIntersection { None, Partial, Full };

        // Conservative view-space frustum test for orbit and pose cameras.
        const double tanHalfHorizontalFov =
            projectionMatrix[0] != 0.0f ? 1.0 / projectionMatrix[0] : std::numeric_limits<double>::infinity();
        const double tanHalfVerticalFov =
            projectionMatrix[5] != 0.0f ? 1.0 / projectionMatrix[5] : std::numeric_limits<double>::infinity();
        // Keep/reject uses a wider frustum; fully-inside stays tight for the child fast-path.
        constexpr double frustumCullMargin = 1.15;
        constexpr size_t cullingSampleCount = 13;
        const double tanHalfHorizontalFovMargin = tanHalfHorizontalFov * frustumCullMargin;
        const double projectionOffsetX = projectionMatrix[8] * tanHalfHorizontalFov;
        const double projectionOffsetY = projectionMatrix[9] * tanHalfVerticalFov;
        const double tanHalfVerticalFovMargin = tanHalfVerticalFov * frustumCullMargin;

        // Sparse samples cannot bound a curved globe patch. In orbit or pose views all 13 samples of a
        // coarse parent can miss the view while its interior is visible. Confirm rejection against
        // the extrema of the entire longitude/latitude/height patch, not just its sample points.
        const bool useGlobePatchBounds = (isOrbitCameraActive || isPoseCameraActive) &&
                                         mapConfig.mapCoordinateSystem.identifier == CoordinateSystemIdentifiers::UnitSphere() &&
                                         (layerIsWebMercator || layerSystemId == CoordinateSystemIdentifiers::EPSG4326());
        std::array<double, 16> globeClipMatrix{};
        if (useGlobePatchBounds) {
            for (int column = 0; column < 4; ++column) {
                for (int row = 0; row < 4; ++row) {
                    for (int k = 0; k < 4; ++k) {
                        globeClipMatrix[column * 4 + row] += double(projectionMatrix[k * 4 + row]) * viewMatrix[column * 4 + k];
                    }
                }
            }
        }
        auto globePatchMayIntersectView = [&](const RectCoord &bounds) {
            const auto a = conversionHelper->convertToRenderSystem(bounds.topLeft);
            const auto b = conversionHelper->convertToRenderSystem(bounds.bottomRight);
            // Do not wrap longitude: a root tile spans the whole globe, not a zero-width seam.
            const double longitudeMin = std::min(a.x, b.x), longitudeMax = std::max(a.x, b.x);
            const double latitudeMin = std::min(a.y, b.y) + M_PI / 2.0;
            const double latitudeMax = std::max(a.y, b.y) + M_PI / 2.0;
            const double minRadius = std::max(0.0, std::min(a.z, b.z));
            const double maxRadius = std::max(minRadius, std::max(a.z, b.z));
            auto maxTrig = [](double cosine, double sine, double lo, double hi) {
                const double peak = std::atan2(sine, cosine);
                const double firstPeak = peak + 2.0 * M_PI * std::ceil((lo - peak) / (2.0 * M_PI));
                if (firstPeak <= hi) {
                    return std::hypot(cosine, sine);
                }
                return std::max(cosine * std::cos(lo) + sine * std::sin(lo), cosine * std::cos(hi) + sine * std::sin(hi));
            };
            auto maxDot = [&](double x, double y, double z) {
                // cos(latitude) is nonnegative, so longitude can be maximized independently first.
                const double horizontal = maxTrig(-x, z, longitudeMin, longitudeMax);
                const double angular = maxTrig(horizontal, y, latitudeMin, latitudeMax);
                return angular * (angular >= 0.0 ? maxRadius : minRadius);
            };
            constexpr double boundsTolerance = 1e-6; // Float/LUT transform precision, in unit-sphere coordinates.
            const auto cameraWorld = *cameraPosition + origin;
            if (maxDot(cameraWorld.x, cameraWorld.y, cameraWorld.z) + boundsTolerance * Vec3DHelper::length(cameraWorld) <
                minRadius * minRadius) {
                return false;
            }

            auto outsidePlane = [&](int row, double sign, double wScale) {
                const double x = wScale * globeClipMatrix[3] + sign * globeClipMatrix[row];
                const double y = wScale * globeClipMatrix[7] + sign * globeClipMatrix[4 + row];
                const double z = wScale * globeClipMatrix[11] + sign * globeClipMatrix[8 + row];
                const double w = wScale * globeClipMatrix[15] + sign * globeClipMatrix[12 + row];
                return maxDot(x, y, z) - x * origin.x - y * origin.y - z * origin.z + w <
                       -boundsTolerance * std::sqrt(x * x + y * y + z * z);
            };
            // Clip-space side planes include padding/vertical displacement. Pose also
            // respects its near/far planes; orbit uses those only for depth precision.
            return !outsidePlane(0, 1.0, frustumCullMargin) && !outsidePlane(0, -1.0, frustumCullMargin) &&
                   !outsidePlane(1, 1.0, frustumCullMargin) && !outsidePlane(1, -1.0, frustumCullMargin) &&
                   !outsidePlane(3, 1.0, 0.0) &&
                   (!isPoseCameraActive || (!outsidePlane(2, 1.0, 1.0) && !outsidePlane(2, -1.0, 1.0)));
        };

        auto classifyFrustumIntersection = [&](const std::array<Vec3D, cullingSampleCount> &cullingViews,
                                               bool cameraInsideTileVolume, bool isSeedLevel, bool testFacingAway = true) {
            // Keep the tile alive when the camera sits inside its displaced volume.
            if (cameraInsideTileVolume) {
                return TileFrustumIntersection::Partial;
            }

            // Test each sphere sample against its own sight line so flat horizon views stay visible.
            auto isFacingAway = [&](const Vec3D &viewPos) {
                const Vec3D normal = viewPos - earthCenterView;
                return normal.x * viewPos.x + normal.y * viewPos.y + normal.z * viewPos.z > 0.0;
            };
            if (testFacingAway && mapConfig.mapCoordinateSystem.identifier == CoordinateSystemIdentifiers::UnitSphere() &&
                std::all_of(cullingViews.begin(), cullingViews.end(), isFacingAway)) {
                return TileFrustumIntersection::None;
            }

            bool anyInFront = false;
            bool outsideLeft = true;
            bool outsideRight = true;
            bool outsideBottom = true;
            bool outsideTop = true;
            bool allInside = true;
            int validPointCount = 0;

            for (const auto &viewPos : cullingViews) {
                if (!std::isfinite(viewPos.x) || !std::isfinite(viewPos.y) || !std::isfinite(viewPos.z)) {
                    allInside = false;
                    continue;
                }

                validPointCount++;
                anyInFront = anyInFront || viewPos.z < 0.0;

                // Depth planes serve raster precision; do not reconstruct them from float
                // projection coefficients (Metal and OpenGL also use different conventions).

                // Widened side planes decide keep/reject (conservative).
                outsideLeft = outsideLeft && !(viewPos.x >= viewPos.z * (tanHalfHorizontalFovMargin - projectionOffsetX));
                outsideRight = outsideRight && !(viewPos.x <= -viewPos.z * (tanHalfHorizontalFovMargin + projectionOffsetX));
                outsideBottom = outsideBottom && !(viewPos.y >= viewPos.z * (tanHalfVerticalFovMargin - projectionOffsetY));
                outsideTop = outsideTop && !(viewPos.y <= -viewPos.z * (tanHalfVerticalFovMargin + projectionOffsetY));

                // Tight side planes decide fully-inside (drives the child fast-path).
                allInside = allInside && viewPos.x >= viewPos.z * (tanHalfHorizontalFov - projectionOffsetX) &&
                            viewPos.x <= -viewPos.z * (tanHalfHorizontalFov + projectionOffsetX) &&
                            viewPos.y >= viewPos.z * (tanHalfVerticalFov - projectionOffsetY) &&
                            viewPos.y <= -viewPos.z * (tanHalfVerticalFov + projectionOffsetY);
            }

            if (validPointCount == 0 || !anyInFront || outsideLeft || outsideRight || outsideBottom || outsideTop) {
                return (isPoseCameraActive || isOrbitCameraActive) && isSeedLevel ? TileFrustumIntersection::Partial
                                                                                  : TileFrustumIntersection::None;
            }

            return allInside ? TileFrustumIntersection::Full : TileFrustumIntersection::Partial;
        };

        // Adjacent custom pyramid levels are not always exact integer multiples.
        std::unordered_set<VisibleTileCandidate> enqueuedCandidates;
        auto pushCandidateChildren = [&](const VisibleTileCandidate &candidate, const RectCoord &parentBounds, bool fullyVisible) {
            const auto &childInfo = zoomLevelInfosWithVirtual.at(candidate.levelIndex + 1);
            const auto &childGeometry = zoomLevelGeometryWithVirtual.at(candidate.levelIndex + 1);

            const int childXMin =
                static_cast<int>(std::floor((parentBounds.topLeft.x - childGeometry.boundsLeft) / childGeometry.tileWidthAdj));
            const int childXMax =
                static_cast<int>(std::ceil((parentBounds.bottomRight.x - childGeometry.boundsLeft) / childGeometry.tileWidthAdj)) -
                1;
            const int childYMin =
                static_cast<int>(std::floor((parentBounds.topLeft.y - childGeometry.boundsTop) / childGeometry.tileHeightAdj));
            const int childYMax =
                static_cast<int>(std::ceil((parentBounds.bottomRight.y - childGeometry.boundsTop) / childGeometry.tileHeightAdj)) -
                1;

            for (int childY = childYMax; childY >= childYMin; --childY) {
                for (int childX = childXMax; childX >= childXMin; --childX) {
                    if (childX < 0 || childX >= childInfo.numTilesX || childY < 0 || childY >= childInfo.numTilesY) {
                        continue;
                    }
                    const VisibleTileCandidate child{childX, childY, candidate.levelIndex + 1};
                    if (enqueuedCandidates.insert(child).second) {
                        candidates.push_back({child, fullyVisible});
                    }
                }
            }
        };

        // Depth-first pyramid walk: reject, accept at target level, or refine.
        const auto &detailSelector = get3dTileDetailSelector();
        // Hoisted out of the walk: a source that declares no availability must not pay for the
        // child lookup on every candidate of every frame.
        const bool checksAvailability = static_cast<bool>(source.tileAvailabilityProvider);

        // Keep a low-detail surround for turns, extending to the ground/terrain horizon.
        // Four tile widths per radius bounds the extra demand independently of viewport detail.
        const double poseSurroundRadiusMeters =
            std::max(1000.0, std::sqrt(2.0 * 6378137.0 * std::max(0.0, cameraAltitudeMeters)) +
                                 std::sqrt(2.0 * 6378137.0 * std::max(0.0, zMax)));
        const double poseSurroundTileWidthMeters = poseSurroundRadiusMeters / 4.0;

        // Ground hidden behind nearer terrain cannot get a pixel. A terrain pose traces the horizon
        // through the loaded DEM tiles and skips tiles that stay below it. The traced DEM is at least
        // as detailed as the drawn mesh, whose vertices can cut a crest lower, so the test keeps a
        // margin of a few pixels above the horizon.
        // Levels by which off-screen ground of a terrain pose is coarser than on screen.
        // Turning towards it shows coarse tiles until the finer ones load, but the surround costs
        // only a few requests; renders of ground-level views kept their quality with eight levels.
        // Each idle round of the source (all selected tiles loaded) refines it by one level.
        const int poseOffscreenLevelPenalty = std::max(3, 8 - source.poseSurroundRefinement);
        const bool isTerrainPose = isPoseCameraActive && !isFlatPose;
        const bool useHorizon = isTerrainPose && useTerrainSlopes && layerIsWebMercator;
        if (useHorizon) {
            const std::array<double, 3> eye{cameraGroundInLayerCoords.x, cameraGroundInLayerCoords.y, cameraAltitudeMeters};
            const double eyeMoveMeters =
                horizonEye ? std::hypot((*horizonEye)[0] - eye[0], (*horizonEye)[1] - eye[1]) * layerMetersPerUnit * cameraGroundScale
                           : std::numeric_limits<double>::infinity();
            if (!horizonEye || horizonRevision != terrainRevision || horizonProvider != terrainProvider.get() || eyeMoveMeters > 0.5 ||
                std::abs((*horizonEye)[2] - eye[2]) > 0.25) {
                const bool curved = mapConfig.mapCoordinateSystem.identifier == CoordinateSystemIdentifiers::UnitSphere();
                horizon.reset(terrainProvider->getElevationTiles(), eye[0], eye[1], eye[2], layerMetersPerUnit * cameraGroundScale,
                              poseSurroundRadiusMeters, curved ? 6378137.0 : 0.0);
                horizonEye = eye;
                horizonRevision = terrainRevision;
                horizonProvider = terrainProvider.get();
            }
        }
        // About four pixels at a typical phone field of view; covers crests the mesh cuts lower.
        constexpr double horizonTangentMargin = 0.002;
        constexpr double horizonMinDistanceMeters = 50.0;
        auto isBehindTerrain = [&](const VisibleTileCandidate &candidate, const RectCoord &bounds, double nearestMeters) {
            if (!useHorizon || !horizon.isValid() || nearestMeters < horizonMinDistanceMeters) return false;
            const double scale = layerMetersPerUnit * cameraGroundScale;
            const double xs[2] = {bounds.topLeft.x, bounds.bottomRight.x};
            const double ys[2] = {bounds.topLeft.y, bounds.bottomRight.y};
            const double centerAzimuth = std::atan2((xs[0] + xs[1]) * 0.5 - cameraGroundInLayerCoords.x,
                                                    (ys[0] + ys[1]) * 0.5 - cameraGroundInLayerCoords.y);
            double minOffset = 0, maxOffset = 0, farthest = 0;
            for (double x : xs) {
                for (double y : ys) {
                    const double dx = x - cameraGroundInLayerCoords.x, dy = y - cameraGroundInLayerCoords.y;
                    double offset = std::atan2(dx, dy) - centerAzimuth;
                    offset = std::remainder(offset, 2.0 * M_PI);
                    minOffset = std::min(minOffset, offset);
                    maxOffset = std::max(maxOffset, offset);
                    farthest = std::max(farthest, std::hypot(dx, dy) * scale);
                }
            }
            if (maxOffset - minOffset >= M_PI) return false;
            const auto peak = tileMaxHeight(candidate, bounds);
            if (!peak) return false;
            // Finer DEM tiles than the one covering the whole tile can hold sharper peaks.
            constexpr double peakMarginMeters = 10.0;
            return horizon.isBelowHorizon(centerAzimuth + minOffset, centerAzimuth + maxOffset, nearestMeters, farthest,
                                          *peak + peakMarginMeters, horizonTangentMargin);
        };

        // Screen pixels covered by a tile's height column: convex hull of its eight corners, clipped
        // to the viewport. Infinite when a corner lies behind the eye.
        auto projectedTileAreaPixels = [&](const RectCoord &bounds, const Coord &topRight, const Coord &bottomLeft, double lowZ,
                                           double highZ) {
            std::vector<Vec2D> points;
            points.reserve(8);
            for (const double z : {lowZ, highZ}) {
                for (const Coord &corner : {Coord(layerSystemId, bounds.topLeft.x, bounds.topLeft.y, z),
                                            Coord(layerSystemId, topRight.x, topRight.y, z),
                                            Coord(layerSystemId, bottomLeft.x, bottomLeft.y, z),
                                            Coord(layerSystemId, bounds.bottomRight.x, bounds.bottomRight.y, z)}) {
                    const auto view = transformToView(corner, viewMatrix, origin);
                    if (view.z >= -distanceEpsilon) return std::numeric_limits<double>::infinity();
                    const auto ndc = projectToScreen(view, projectionMatrix);
                    // A non-finite point would break the ordering the hull sorts by.
                    if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y)) return std::numeric_limits<double>::infinity();
                    points.push_back(Vec2D(ndc.x * width * 0.5, ndc.y * height * 0.5));
                }
            }
            // Monotone chain hull.
            std::sort(points.begin(), points.end(), [](const Vec2D &a, const Vec2D &b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
            auto cross = [](const Vec2D &o, const Vec2D &a, const Vec2D &b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
            std::vector<Vec2D> hull(2 * points.size(), Vec2D(0.0, 0.0));
            size_t k = 0;
            for (size_t i = 0; i < points.size(); ++i) {
                while (k >= 2 && cross(hull[k - 2], hull[k - 1], points[i]) <= 0) --k;
                hull[k++] = points[i];
            }
            for (size_t i = points.size() - 1, t = k + 1; i > 0; --i) {
                while (k >= t && cross(hull[k - 2], hull[k - 1], points[i - 1]) <= 0) --k;
                hull[k++] = points[i - 1];
            }
            hull.erase(hull.begin() + (k > 0 ? k - 1 : 0), hull.end());
            // Clip against the viewport (Sutherland-Hodgman).
            const double halfW = width * 0.5, halfH = height * 0.5;
            auto clip = [](const std::vector<Vec2D> &in, auto inside, auto intersect) {
                std::vector<Vec2D> out;
                for (size_t i = 0; i < in.size(); ++i) {
                    const Vec2D &cur = in[i], &prev = in[(i + in.size() - 1) % in.size()];
                    if (inside(cur)) {
                        if (!inside(prev)) out.push_back(intersect(prev, cur));
                        out.push_back(cur);
                    } else if (inside(prev)) {
                        out.push_back(intersect(prev, cur));
                    }
                }
                return out;
            };
            auto atX = [](double x) { return [x](const Vec2D &a, const Vec2D &b) { const double t = (x - a.x) / (b.x - a.x); return Vec2D(x, a.y + t * (b.y - a.y)); }; };
            auto atY = [](double y) { return [y](const Vec2D &a, const Vec2D &b) { const double t = (y - a.y) / (b.y - a.y); return Vec2D(a.x + t * (b.x - a.x), y); }; };
            hull = clip(hull, [=](const Vec2D &p) { return p.x >= -halfW; }, atX(-halfW));
            hull = clip(hull, [=](const Vec2D &p) { return p.x <= halfW; }, atX(halfW));
            hull = clip(hull, [=](const Vec2D &p) { return p.y >= -halfH; }, atY(-halfH));
            hull = clip(hull, [=](const Vec2D &p) { return p.y <= halfH; }, atY(halfH));
            double area = 0;
            for (size_t i = 0; i < hull.size(); ++i) {
                const Vec2D &a = hull[i], &b = hull[(i + 1) % hull.size()];
                area += a.x * b.y - b.x * a.y;
            }
            return std::abs(area) * 0.5;
        };

        while (!candidates.empty()) {
            CoveringTileCandidate stackEntry = candidates.back();
            candidates.pop_back();
            VisibleTileCandidate candidate = stackEntry.tile;
            bool fullyVisible = stackEntry.fullyVisible;
            bool surroundOnly = false;
            bool outsideView = false; // kept for the surroundings only, not seen by the frustum
            bool nearCameraOnly = false;
            double surroundTileWidthMeters = 0.0;

            const Tiled2dMapZoomLevelInfo &zoomLevelInfo = zoomLevelInfosWithVirtual.at(candidate.levelIndex);
            const auto tileBounds = makeCandidateBounds(candidate);
            const Coord topRight(layerSystemId, tileBounds.bottomRight.x, tileBounds.topLeft.y, tileBounds.topLeft.z);
            const Coord bottomLeft(layerSystemId, tileBounds.topLeft.x, tileBounds.bottomRight.y, tileBounds.bottomRight.z);
            const double distanceToCameraGroundLayerUnits =
                coordsutil::closestDistanceToRectCoord2d(cameraGroundInLayerCoords.x, cameraGroundInLayerCoords.y, tileBounds);
            const bool cameraInsideTileVolume = (isPoseCameraActive || isOrbitCameraActive) &&
                                                distanceToCameraGroundLayerUnits <= distanceEpsilon &&
                                                cameraAltitudeMeters >= zMin && cameraAltitudeMeters <= zMax;
            const bool nearCameraTile =
                (isPoseCameraActive || isOrbitCameraActive) && nearCameraRadiusEnabled &&
                (longitudeGroundScale == 1.0
                     ? distanceToCameraGroundLayerUnits
                     : closestGroundDistanceLayerUnits(cameraGroundInLayerCoords.x, cameraGroundInLayerCoords.y, tileBounds)) <=
                    nearCameraRadiusLayerUnits;

            // Sample the tile footprint at both displacement extremes.
            // All eight corners of the height column: a plane rejects the column only if it rejects
            // every corner, and the footprint corners at their own height lie inside the column.
            const Coord topLeftMin = Coord(layerSystemId, tileBounds.topLeft.x, tileBounds.topLeft.y, zMin);
            const Coord topRightMin = Coord(layerSystemId, topRight.x, topRight.y, zMin);
            const Coord bottomLeftMin = Coord(layerSystemId, bottomLeft.x, bottomLeft.y, zMin);
            const Coord bottomRightMin = Coord(layerSystemId, tileBounds.bottomRight.x, tileBounds.bottomRight.y, zMin);
            const Coord topLeftMax = Coord(layerSystemId, tileBounds.topLeft.x, tileBounds.topLeft.y, zMax);
            const Coord topRightMax = Coord(layerSystemId, topRight.x, topRight.y, zMax);
            const Coord bottomLeftMax = Coord(layerSystemId, bottomLeft.x, bottomLeft.y, zMax);
            const Coord bottomRightMax = Coord(layerSystemId, tileBounds.bottomRight.x, tileBounds.bottomRight.y, zMax);

            const Coord tileCenter = Coord(layerSystemId, tileBounds.topLeft.x * 0.5 + tileBounds.bottomRight.x * 0.5,
                                           tileBounds.topLeft.y * 0.5 + tileBounds.bottomRight.y * 0.5,
                                           tileBounds.topLeft.z * 0.5 + tileBounds.bottomRight.z * 0.5);

            const auto tileCenterView = transformToView(tileCenter, viewMatrix, origin);

            const bool isSeedLevel = candidate.levelIndex == minZoomLevelIndex;

            if (!fullyVisible) {
                // Coarse globe tiles can span a hemisphere, so corners alone are not enough.
                const double zMid = (zMin + zMax) * 0.5;
                const Coord topEdge(layerSystemId, (tileBounds.topLeft.x + topRight.x) * 0.5,
                                    (tileBounds.topLeft.y + topRight.y) * 0.5, zMid);
                const Coord bottomEdge(layerSystemId, (bottomLeft.x + tileBounds.bottomRight.x) * 0.5,
                                       (bottomLeft.y + tileBounds.bottomRight.y) * 0.5, zMid);
                const Coord leftEdge(layerSystemId, (tileBounds.topLeft.x + bottomLeft.x) * 0.5,
                                     (tileBounds.topLeft.y + bottomLeft.y) * 0.5, zMid);
                const Coord rightEdge(layerSystemId, (topRight.x + tileBounds.bottomRight.x) * 0.5,
                                      (topRight.y + tileBounds.bottomRight.y) * 0.5, zMid);

                const std::array<Vec3D, cullingSampleCount> cullingViews = {
                    transformToView(topLeftMax, viewMatrix, origin),
                    transformToView(topRightMax, viewMatrix, origin),
                    transformToView(bottomLeftMin, viewMatrix, origin),
                    transformToView(bottomRightMin, viewMatrix, origin),
                    transformToView(topLeftMin, viewMatrix, origin),
                    transformToView(topRightMin, viewMatrix, origin),
                    transformToView(bottomLeftMax, viewMatrix, origin),
                    transformToView(bottomRightMax, viewMatrix, origin),
                    tileCenterView,
                    transformToView(topEdge, viewMatrix, origin),
                    transformToView(bottomEdge, viewMatrix, origin),
                    transformToView(leftEdge, viewMatrix, origin),
                    transformToView(rightEdge, viewMatrix, origin)};

                auto intersection = classifyFrustumIntersection(cullingViews, cameraInsideTileVolume, isSeedLevel);
                bool rejectedBySlabs = false;
                if (isPoseCameraActive && !isFlatPose && !cameraInsideTileVolume && !isSeedLevel &&
                    intersection == TileFrustumIntersection::Partial) {
                    // The terrain envelope is a column of 20 km. Next to a slightly pitched eye its low
                    // samples lie below the view and its high samples beside it, so no single plane
                    // rejects it and the tile would get full detail. Test the column in height slabs
                    // around the eye instead: the tile stays visible if any slab is.
                    std::array<double, 7> heights{zMin,
                                                  cameraAltitudeMeters - 1000.0,
                                                  cameraAltitudeMeters - 100.0,
                                                  cameraAltitudeMeters,
                                                  cameraAltitudeMeters + 100.0,
                                                  cameraAltitudeMeters + 1000.0,
                                                  zMax};
                    // With DEM data the column shrinks to the tile's own heights plus a margin for detail
                    // the loaded DEM level smooths away.
                    double tileZMin = zMin, tileZMax = zMax;
                    if (useTerrainSlopes) {
                        const double groundMetersPerLayerUnit = layerMetersPerUnit * mercatorGroundScale(tileCenter.y);
                        if (const auto &slope = slopeFor(candidate, tileBounds, groundMetersPerLayerUnit)) {
                            const double margin = 100.0 + 0.25 * (slope->maxHeight - slope->minHeight);
                            tileZMin = std::clamp(slope->minHeight - margin, zMin, zMax);
                            // Sparse samples can miss a peak; the DEM's block maxima cannot.
                            double top = slope->maxHeight + margin;
                            if (const auto peak = tileMaxHeight(candidate, tileBounds)) top = std::max(top, *peak + margin);
                            tileZMax = std::clamp(top, zMin, zMax);
                        }
                    }
                    heights.front() = tileZMin;
                    heights.back() = tileZMax;
                    for (auto &height : heights) height = std::clamp(height, tileZMin, tileZMax);
                    auto at = [&](double x, double y, double z) {
                        return transformToView(Coord(layerSystemId, x, y, z), viewMatrix, origin);
                    };
                    const double xL = tileBounds.topLeft.x, xR = tileBounds.bottomRight.x;
                    const double yT = tileBounds.topLeft.y, yB = tileBounds.bottomRight.y;
                    const double xM = (xL + xR) * 0.5, yM = (yT + yB) * 0.5;
                    bool anySlabVisible = false;
                    bool anySlab = false;
                    for (size_t i = 0; i + 1 < heights.size() && !anySlabVisible; ++i) {
                        const double zLow = heights[i], zHigh = heights[i + 1];
                        if (zHigh <= zLow) continue;
                        anySlab = true;
                        const double zSlab = (zLow + zHigh) * 0.5;
                        const std::array<Vec3D, cullingSampleCount> slabViews = {
                            at(xL, yT, zLow),  at(xR, yT, zLow),  at(xL, yB, zLow),  at(xR, yB, zLow),
                            at(xL, yT, zHigh), at(xR, yT, zHigh), at(xL, yB, zHigh), at(xR, yB, zHigh),
                            at(xM, yM, zSlab), at(xM, yT, zSlab), at(xM, yB, zSlab), at(xL, yM, zSlab),
                            at(xR, yM, zSlab)};
                        // The sphere's back-face test holds for ground at sea level only: terrain above the
                        // eye faces away from it and is still in view. The terrain horizon decides occlusion.
                        anySlabVisible = classifyFrustumIntersection(slabViews, false, false, false) != TileFrustumIntersection::None ||
                                         (useGlobePatchBounds &&
                                          globePatchMayIntersectView(RectCoord(Coord(layerSystemId, xL, yT, zHigh),
                                                                               Coord(layerSystemId, xR, yB, zLow))));
                    }
                    if (anySlab && !anySlabVisible) {
                        intersection = TileFrustumIntersection::None;
                        rejectedBySlabs = true;
                    }
                }
                if (isOrbitCameraActive && intersection == TileFrustumIntersection::Partial &&
                    (cameraInsideTileVolume || nearCameraTile)) {
                    // Near tiles stay alive for turning even outside the frustum. The terrain envelope
                    // (zMin..zMax) is a column of 20 km that cuts every view, so test a band around the
                    // terrain height under the eye to tell the tiles apart that the view cannot see.
                    constexpr double surroundBandMeters = 100.0;
                    const double zLow = focusPointAltitude - surroundBandMeters;
                    const double zHigh = focusPointAltitude + surroundBandMeters;
                    auto at = [&](double x, double y, double z) {
                        return transformToView(Coord(layerSystemId, x, y, z), viewMatrix, origin);
                    };
                    const double xL = tileBounds.topLeft.x, xR = tileBounds.bottomRight.x;
                    const double yT = tileBounds.topLeft.y, yB = tileBounds.bottomRight.y;
                    const double xM = (xL + xR) * 0.5, yM = (yT + yB) * 0.5;
                    const std::array<Vec3D, cullingSampleCount> nearViews = {
                        at(xL, yT, zLow),  at(xR, yT, zLow),  at(xL, yB, zLow),  at(xR, yB, zLow),
                        at(xL, yT, zHigh), at(xR, yT, zHigh), at(xL, yB, zHigh), at(xR, yB, zHigh),
                        at(xM, yM, static_cast<double>(focusPointAltitude)),
                        at(xM, yT, static_cast<double>(focusPointAltitude)), at(xM, yB, static_cast<double>(focusPointAltitude)),
                        at(xL, yM, static_cast<double>(focusPointAltitude)), at(xR, yM, static_cast<double>(focusPointAltitude))};
                    outsideView = classifyFrustumIntersection(nearViews, false, isSeedLevel) == TileFrustumIntersection::None;
                }
                if (intersection == TileFrustumIntersection::None && useGlobePatchBounds && !rejectedBySlabs &&
                    globePatchMayIntersectView(tileBounds)) {
                    intersection = TileFrustumIntersection::Partial; // Refine; intersection is not proof of full visibility.
                }
                if (intersection == TileFrustumIntersection::None && nearCameraTile) {
                    // The near-camera exception prevents holes behind an oblique camera, but it must
                    // not extend viewport detail throughout the whole radius. Treat it like the
                    // bounded pose surround, with a graduated detail buffer for camera turns.
                    surroundOnly = true;
                    nearCameraOnly = true;
                    intersection = TileFrustumIntersection::Partial;
                }
                if (intersection == TileFrustumIntersection::None && isPoseCameraActive && layerIsWebMercator &&
                    distanceToCameraGroundLayerUnits * layerMetersPerUnit * cameraGroundScale <= poseSurroundRadiusMeters) {
                    surroundOnly = true;
                    surroundTileWidthMeters = poseSurroundTileWidthMeters;
                    intersection = TileFrustumIntersection::Partial;
                }
                if (intersection == TileFrustumIntersection::None) {
                    // Mask layers need the inverse of the selected area.
                    clipCandidateFromViewBounds(tileBounds.topLeft, topRight, tileBounds.bottomRight, bottomLeft);
                    continue;
                }
                // Fully visible parents do not need another frustum test for their children.
                fullyVisible = intersection == TileFrustumIntersection::Full;
            }

            // Off-screen ground is tested too: hidden ground stays hidden when the eye turns.
            if (!isSeedLevel && !cameraInsideTileVolume &&
                isBehindTerrain(candidate, tileBounds, distanceToCameraGroundLayerUnits * layerMetersPerUnit * cameraGroundScale)) {
                clipCandidateFromViewBounds(tileBounds.topLeft, topRight, tileBounds.bottomRight, bottomLeft);
                continue;
            }

            if (!validViewBounds) {
                validViewBounds = true;
            }

            // Refining into a quad whose four children all fail to exist would emit nothing for
            // that ground at all: those tiles are dropped below, and the parent fallback layers are
            // derived from the tiles that do get emitted, so the parent would never appear either.
            // Stopping here makes this tile the leaf instead - the deepest one that does exist.
            // Only direct children are consulted: a source is expected to be downward closed, so
            // "no children here" means nothing deeper exists either. The lookup sits last in the
            // condition so it is skipped whenever the level test already settled the answer, and
            // the tile info is built inside it so a source without availability constructs nothing.
            bool lastLevel = candidate.levelIndex == maxLevelAvailable ||
                             (checksAvailability &&
                              hasNoAvailableChildren(Tiled2dMapTileInfo(tileBounds, candidate.x, candidate.y, 0,
                                                                        zoomLevelInfo.zoomLevelIdentifier,
                                                                        zoomLevelInfo.zoom),
                                                     [&](const Tiled2dMapTileInfo &child) {
                                                         return source.isTileKnownUnavailable(child);
                                                     }));
            // An orbit eye near the terrain keeps a ring of tiles around it alive; the part of the
            // ring outside the view only needs coarse detail. Near-camera-only tiles use the
            // graduated distance penalty below instead of accumulating both reductions.
            constexpr int orbitSurroundLevelPenalty = 3;
            const int terrainDesiredLevelIndex =
                detailSelector.needsTerrainDesiredLevelIndex()
                    ? std::max(0, desiredLevelIndexForTile(candidate, tileBounds, tileCenterView) -
                                      (isOrbitCameraActive && outsideView && !nearCameraOnly ? orbitSurroundLevelPenalty : 0))
                    : candidate.levelIndex;
            const Tiled2dMap3dTileDetailSelectionContext detailSelectionContext{candidate.levelIndex,
                                                                                terrainDesiredLevelIndex,
                                                                                layerSystemId,
                                                                                focusPointAltitude,
                                                                                width,
                                                                                height,
                                                                                zoomInfo.zoomLevelScaleFactor,
                                                                                focusPointInLayerCoords,
                                                                                tileCenter,
                                                                                tileBounds,
                                                                                viewMatrix,
                                                                                projectionMatrix,
                                                                                origin,
                                                                                *conversionHelper};
            bool preciseEnough;
            int branchLevelPenalty = 0;
            if (isTerrainPose && surroundOnly) {
                // A terrain pose keeps a coarse turn buffer all around: off-screen ground gets the
                // detail it would have on screen, a few levels coarser. Ground just off-screen is reached
                // through an on-screen parent and may already be finer; it stays at that level, since a
                // coarser tile would overlap the on-screen leaves, but is never refined further.
                const int offscreenLevelIndex = std::max(0, terrainDesiredLevelIndex - poseOffscreenLevelPenalty);
                preciseEnough = candidate.levelIndex >= offscreenLevelIndex;
                branchLevelPenalty = poseOffscreenLevelPenalty;
            } else if (nearCameraOnly) {
                // Keep a useful buffer for camera turns without restoring full viewport detail over
                // the entire near-camera disk. The first off-screen ring is one level coarser and
                // detail then falls logarithmically with ground distance, capped at five levels.
                const double distanceMeters = distanceToCameraGroundLayerUnits * layerMetersPerUnit * cameraGroundScale;
                const double detailedBufferRadiusMeters =
                    std::clamp(nearCameraRadiusMeters * 0.1, 250.0, 1000.0);
                const double distanceRatio =
                    std::max(1.0, distanceMeters / detailedBufferRadiusMeters);
                const int levelPenalty = static_cast<int>(std::ceil(
                    std::clamp(1.0 + 1.5 * std::log2(distanceRatio), 1.0, 5.0)));
                preciseEnough = candidate.levelIndex >= std::max(0, terrainDesiredLevelIndex - levelPenalty);
                branchLevelPenalty = levelPenalty;
            } else if (surroundOnly) {
                preciseEnough =
                    std::max(std::abs(tileBounds.bottomRight.x - tileBounds.topLeft.x),
                             std::abs(tileBounds.bottomRight.y - tileBounds.topLeft.y)) *
                        layerMetersPerUnit * cameraGroundScale <= surroundTileWidthMeters;
            } else {
                preciseEnough = detailSelector.isPreciseEnough(detailSelectionContext);
            }

            // A tile near the horizon covers a few pixel rows yet costs a full request. Split a visible
            // terrain pose tile only while it covers the minimum pixel coverage: the convex hull of its
            // footprint at its lowest and highest DEM height, clipped to the viewport. Occlusion is
            // ignored, so the area only overestimates. At 16384 most leaves covered a quarter of a
            // 256 px tile's 1.3-texel footprint (about 39k px); 32768 needs 30% fewer imagery tiles
            // without visible loss.
            constexpr double poseMinPixels = 32768.0;
            // Without a DEM provider there are no height ranges to project.
            if (usesFootprintLod && useTerrainSlopes && !preciseEnough && !lastLevel && !surroundOnly && !nearCameraOnly &&
                !cameraInsideTileVolume) {
                const double groundMetersPerLayerUnit = layerMetersPerUnit * mercatorGroundScale(tileCenter.y);
                if (const auto &slope = slopeFor(candidate, tileBounds, groundMetersPerLayerUnit)) {
                    const double area = projectedTileAreaPixels(tileBounds, topRight, bottomLeft, slope->minHeight, slope->maxHeight);
                    // Dead band against pose jitter: a split tile stays split down to 80% of the minimum,
                    // a leaf splits only from 125%.
                    const Tiled2dMapTileInfo tile(tileBounds, candidate.x, candidate.y, 0, zoomLevelInfo.zoomLevelIdentifier, zoomLevelInfo.zoom);
                    const double threshold =
                        poseMinPixels * (previousParents.count(tile) ? 0.8 : (previousLeaves.count(tile) ? 1.25 : 1.0));
                    if (area < threshold) preciseEnough = true;
                }
            }

            bool isVirtual = topMostZoomLevel > zoomLevelInfo.zoomLevelIdentifier;

            if (!isVirtual && (preciseEnough || lastLevel)) {
                int t = 0;
                double priority = std::sqrt(std::pow(tileCenterView.x - focusPointView.x, 2.0) +
                                            std::pow(tileCenterView.y - focusPointView.y, 2.0) +
                                            std::pow(tileCenterView.z - focusPointView.z, 2.0)) *
                                  priorityScale;
                if (isPoseCameraActive) {
                    // Use the same closest-point distance as the LOD calculation so close, high-detail
                    // pose tiles are requested before lower-detail tiles farther away.
                    priority = distanceToCameraGroundLayerUnits * layerMetersPerUnit;
                    if (surroundOnly) priority += priorityScale;
                }
                auto tileInfo = Tiled2dMapTileInfo(tileBounds, candidate.x, candidate.y, t, zoomLevelInfo.zoomLevelIdentifier,
                                                   zoomLevelInfo.zoom);
                tileInfo.precisionMetric = precisionMetricForTile(tileBounds);

                // Refinement can descend past the depth a source has in this region, so drop those
                // tiles here rather than building them and discarding them again downstream. The
                // ancestor walk below is deliberately left alone: skipping a parent there would cut
                // the chain and leave the area with no coverage at all.
                if (!source.isTileKnownUnavailable(tileInfo)) {
                    visibleTilesVec.push_back(std::make_pair(
                        candidate, PrioritizedTiled2dMapTileInfo(tileInfo, priority)));

                    // A leaf whose own footprint is served by its parent level may be merged into
                    // the parent below. Hysteresis: a merged group stays merged until a child clearly
                    // needs its level, and a split group stays split until the children clearly do not.
                    // Only masked sources: an unmasked parent would draw under its finer children.
                    if (isTerrainPose && zoomInfo.maskTile && layerIsWebMercator && candidate.levelIndex > minZoomLevelIndex &&
                        zoomLevelInfosWithVirtual.at(candidate.levelIndex - 1).zoomLevelIdentifier >= topMostZoomLevel) {
                        const VisibleTileCandidate parent{candidate.x >> 1, candidate.y >> 1, candidate.levelIndex - 1};
                        const auto &parentLevel = zoomLevelInfosWithVirtual.at(parent.levelIndex);
                        const Tiled2dMapTileInfo parentTile(makeCandidateBounds(parent), parent.x, parent.y, 0,
                                                            parentLevel.zoomLevelIdentifier, parentLevel.zoom);
                        // The x >> 1 parent only covers its children in a doubling pyramid, and an
                        // unavailable parent would drop the children without replacing them.
                        const bool dyadic = parentLevel.numTilesX * 2 == zoomLevelInfo.numTilesX &&
                                            parentLevel.numTilesY * 2 == zoomLevelInfo.numTilesY;
                        const double deadBand =
                            previousLeaves.count(parentTile) ? 1.1 : (previousLeaves.count(tileInfo) ? 0.9 : 1.0);
                        const int coarsestNeed =
                            dyadic ? std::max(0, desiredLevelIndexForTile(candidate, tileBounds, tileCenterView, deadBand) -
                                                     branchLevelPenalty)
                                   : candidate.levelIndex;
                        if (coarsestNeed < candidate.levelIndex && !source.isTileKnownUnavailable(parentTile)) {
                            coarsenableLeaves.insert(candidate);
                        }
                    }

                    maxLevel = std::max(maxLevel, zoomLevelInfo.zoomLevelIdentifier);
                }
                continue;
            }

            if ((!preciseEnough || isVirtual) && !lastLevel) {
                // Virtual tiles cannot draw, so they keep descending until a real level.
                pushCandidateChildren(candidate, tileBounds, fullyVisible);
            }
        }

        // Mixed levels: where at least two children of a split tile do not need their level, one
        // parent request replaces them. The parent is drawn masked by its remaining, finer children.
        if (!coarsenableLeaves.empty()) {
            std::unordered_map<VisibleTileCandidate, int> coarsenableChildren;
            for (const auto &leaf : coarsenableLeaves) {
                coarsenableChildren[VisibleTileCandidate{leaf.x >> 1, leaf.y >> 1, leaf.levelIndex - 1}]++;
            }
            std::vector<std::pair<VisibleTileCandidate, PrioritizedTiled2dMapTileInfo>> mergedTiles;
            mergedTiles.reserve(visibleTilesVec.size());
            std::unordered_map<VisibleTileCandidate, size_t> mergedParentIndex;
            for (auto &entry : visibleTilesVec) {
                if (coarsenableLeaves.count(entry.first) != 0) {
                    const VisibleTileCandidate parent{entry.first.x >> 1, entry.first.y >> 1, entry.first.levelIndex - 1};
                    if (coarsenableChildren[parent] >= 2) {
                        const auto existing = mergedParentIndex.find(parent);
                        if (existing != mergedParentIndex.end()) {
                            auto &merged = mergedTiles[existing->second].second;
                            merged.priority = std::min(merged.priority, entry.second.priority);
                        } else {
                            const auto &parentLevel = zoomLevelInfosWithVirtual.at(parent.levelIndex);
                            const auto parentBounds = makeCandidateBounds(parent);
                            auto parentInfo = Tiled2dMapTileInfo(parentBounds, parent.x, parent.y, 0,
                                                                 parentLevel.zoomLevelIdentifier, parentLevel.zoom);
                            parentInfo.precisionMetric = precisionMetricForTile(parentBounds);
                            mergedParentIndex.emplace(parent, mergedTiles.size());
                            mergedTiles.emplace_back(parent, PrioritizedTiled2dMapTileInfo(parentInfo, entry.second.priority));
                        }
                        continue;
                    }
                }
                mergedTiles.push_back(std::move(entry));
            }
            visibleTilesVec = std::move(mergedTiles);
        }

        if (shouldComputeCurrentViewBounds) {
            currentViewBounds = gpc_get_polygon_coord(&currentViewBoundsPolygon, layerSystemId);
        }

        if (!validViewBounds) {
            if (shouldComputeCurrentViewBounds) {
                gpc_free_polygon(&currentViewBoundsPolygon);
            }
            return;
        }

        std::sort(visibleTilesVec.begin(), visibleTilesVec.end(),
                  [](const auto &lhs, const auto &rhs) { return lhs.second.priority < rhs.second.priority; });

        std::vector<VisibleTilesLayer> layers;
        const int numPreviousLayers = forceDrawPreviousLayers ? std::max(1, zoomInfo.numDrawPreviousLayers) : zoomInfo.numDrawPreviousLayers;
        const auto dataBounds = layerConfig->getBounds();
        const std::optional<RectCoord> availableDataBounds =
            dataBounds.has_value() ? std::make_optional(conversionHelper->convertRect(layerSystemId, *dataBounds)) : std::nullopt;

        // Later layers are parent fallbacks while child tiles load.
        for (int previousLayerOffset = 0; (previousLayerOffset <= numPreviousLayers || zoomInfo.maskTile);
             previousLayerOffset++) {

            VisibleTilesLayer curVisibleTiles(-previousLayerOffset, 0);

            std::vector<std::pair<VisibleTileCandidate, PrioritizedTiled2dMapTileInfo>> nextVisibleTilesVec;

            bool allTopMost = true;

            for (auto &tile : visibleTilesVec) {
                const auto &tileBounds = tile.second.tileInfo.bounds;
                if (!candidateIntersectsViewBoundsMask(tileBounds)) {
                    continue;
                }

                if (availableDataBounds.has_value()) {
                    const auto &availableTiles = *availableDataBounds;
                    const Tiled2dMapZoomLevelInfo &zoomLevelInfo = zoomLevelInfosWithVirtual.at(tile.first.levelIndex);

                    RectCoord layerBounds = zoomLevelInfo.bounds;
                    const bool leftToRight = layerBounds.topLeft.x < layerBounds.bottomRight.x;
                    const bool topToBottom = layerBounds.topLeft.y < layerBounds.bottomRight.y;

                    const double boundsRatio =
                        std::abs(((zoomLevelInfo.bounds.bottomRight.y - zoomLevelInfo.bounds.topLeft.y) / zoomLevelInfo.numTilesY) /
                                 ((zoomLevelInfo.bounds.bottomRight.x - zoomLevelInfo.bounds.topLeft.x) / zoomLevelInfo.numTilesX));
                    const double tileWidth = zoomLevelInfo.tileWidthLayerSystemUnits;
                    const double tileHeight = zoomLevelInfo.tileWidthLayerSystemUnits * boundsRatio;
                    const double tLength = tileWidth / tilePixelSize;
                    const double tHeight = tileHeight / tilePixelSize;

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
                    int min_left = std::max(0, min_left_pixel / tilePixelSize);

                    int max_left_pixel = floor((maxAvailableX - originX) / tLength);
                    int max_left = std::min(zoomLevelInfo.numTilesX, max_left_pixel / tilePixelSize);

                    int min_top_pixel = floor((minAvailableY - originY) / tHeight);
                    int min_top = std::max(0, min_top_pixel / tilePixelSize);

                    int max_top_pixel = floor((maxAvailableY - originY) / tHeight);
                    int max_top = std::min(zoomLevelInfo.numTilesY, max_top_pixel / tilePixelSize);

                    if (tile.second.tileInfo.x < min_left) {
                        continue;
                    }
                    if (tile.second.tileInfo.x > max_left) {
                        continue;
                    }
                    if (tile.second.tileInfo.y < min_top) {
                        continue;
                    }
                    if (tile.second.tileInfo.y > max_top) {
                        continue;
                    }
                }

                tile.second.tileInfo.tessellationFactor =
                    std::min(std::max(0, maxLevel - tile.second.tileInfo.zoomIdentifier), maxTessellationFactor);
                curVisibleTiles.visibleTiles.insert(tile.second);

                if (allTopMost && tile.second.tileInfo.zoomIdentifier != topMostZoomLevel) {
                    allTopMost = false;
                }

                std::hash_combine(visibleTileHash, std::hash<Tiled2dMapTileInfo>{}(tile.second.tileInfo));
                if (includePrecisionMetricInVisibleTileHash) {
                    std::hash_combine(visibleTileHash, quantizeHashValue(tile.second.tileInfo.precisionMetric, 10000.0));
                }

                if (tile.first.levelIndex > 0 &&
                    zoomLevelInfosWithVirtual.at(tile.first.levelIndex - 1).zoomLevelIdentifier >= topMostZoomLevel &&
                    (previousLayerOffset < numPreviousLayers || zoomInfo.maskTile)) {

                    const Tiled2dMapZoomLevelInfo &zoomLevelInfo = zoomLevelInfosWithVirtual.at(tile.first.levelIndex - 1);
                    const double boundsRatio =
                        std::abs(((zoomLevelInfo.bounds.bottomRight.y - zoomLevelInfo.bounds.topLeft.y) / zoomLevelInfo.numTilesY) /
                                 ((zoomLevelInfo.bounds.bottomRight.x - zoomLevelInfo.bounds.topLeft.x) / zoomLevelInfo.numTilesX));
                    const double tileWidth = zoomLevelInfo.tileWidthLayerSystemUnits;
                    const double tileHeight = zoomLevelInfo.tileWidthLayerSystemUnits * boundsRatio;

                    RectCoord layerBounds = zoomLevelInfo.bounds;
                    layerBounds = conversionHelper->convertRect(layerSystemId, layerBounds);

                    const bool leftToRight = layerBounds.topLeft.x < layerBounds.bottomRight.x;
                    const bool topToBottom = layerBounds.topLeft.y < layerBounds.bottomRight.y;
                    const double tileWidthAdj = leftToRight ? tileWidth : -tileWidth;
                    const double tileHeightAdj = topToBottom ? tileHeight : -tileHeight;

                    const double boundsLeft = layerBounds.topLeft.x;
                    const double boundsTop = layerBounds.topLeft.y;

                    VisibleTileCandidate parent;
                    parent.levelIndex = tile.first.levelIndex - 1;
                    parent.x = floor((tile.second.tileInfo.bounds.topLeft.x - boundsLeft) / tileWidthAdj);
                    parent.y = floor((tile.second.tileInfo.bounds.topLeft.y - boundsTop) / tileHeightAdj);

                    const Coord topLeft = Coord(layerSystemId, parent.x * tileWidthAdj + boundsLeft,
                                                parent.y * tileHeightAdj + boundsTop, focusPointAltitude);
                    const Coord bottomRight =
                        Coord(layerSystemId, topLeft.x + tileWidthAdj, topLeft.y + tileHeightAdj, focusPointAltitude);

                    const RectCoord rect(topLeft, bottomRight);
                    int t = 0;
                    // Request the immediate terrain fallback before its detail tile so a slow DEM or
                    // vector decode does not leave the new view empty. Deeper ancestors still follow
                    // the detail tiles; loading the whole pyramid first would delay useful resolution.
                    const bool immediateTerrainFallback = source.displacedTerrainTileSelectionEnabled &&
                                                          previousLayerOffset == 0;
                    // Priorities accumulate from the child. The next increment must also undo
                    // the immediate fallback's boost so older ancestors follow detail strictly.
                    const int parentPriorityOffset = previousLayerOffset +
                                                     (source.displacedTerrainTileSelectionEnabled ? 1 : 0);
                    double priority = ((isFlatPose || immediateTerrainFallback) ? -priorityScale
                                                                                 : parentPriorityOffset * priorityScale) +
                                      tile.second.priority;
                    auto parentTileInfo = Tiled2dMapTileInfo(rect, parent.x, parent.y, t, zoomLevelInfo.zoomLevelIdentifier,
                                                             zoomLevelInfo.zoom);
                    parentTileInfo.precisionMetric = tile.second.tileInfo.precisionMetric;
                    nextVisibleTilesVec.push_back(
                        std::make_pair(parent, PrioritizedTiled2dMapTileInfo(parentTileInfo, priority)));
                }
            }

            visibleTilesVec = nextVisibleTilesVec;

            layers.push_back(curVisibleTiles);

            if (allTopMost) {
                break;
            }
        }

        currentZoomLevelIdentifier = maxLevel;

        std::hash_combine(visibleTileHash, std::hash<int>{}(maxLevel));
        std::hash_combine(visibleTileHash, std::hash<::MapCamera3dMode>{}(cameraMode));
        std::hash_combine(visibleTileHash, std::hash<bool>{}(maskTileGeometryTileSelectionOptimizationEnabled));
        if (isFlatPose) {
            // Rendering still receives every pose. Rebuild demand/masks only when their
            // output changes, including loading order across levels and fallback clipping.
            std::vector<PrioritizedTiled2dMapTileInfo> prioritizedTiles;
            for (const auto &layer : layers) {
                std::hash_combine(visibleTileHash, layer.targetZoomLevelOffset);
                std::hash_combine(visibleTileHash, layer.visibleTiles.size());
                prioritizedTiles.insert(prioritizedTiles.end(), layer.visibleTiles.begin(), layer.visibleTiles.end());
            }
            std::sort(prioritizedTiles.begin(), prioritizedTiles.end());
            for (const auto &tile : prioritizedTiles) {
                std::hash_combine(visibleTileHash, std::hash<Tiled2dMapTileInfo>{}(tile.tileInfo));
                std::hash_combine(visibleTileHash, tile.tileInfo.tessellationFactor);
            }
            auto hashRing = [&](const std::vector<Coord> &ring) {
                std::hash_combine(visibleTileHash, ring.size());
                for (const auto &point : ring) {
                    std::hash_combine(visibleTileHash, std::hash<double>{}(point.x));
                    std::hash_combine(visibleTileHash, std::hash<double>{}(point.y));
                }
            };
            if (shouldComputeCurrentViewBounds) {
                std::hash_combine(visibleTileHash, currentViewBounds.size());
                for (const auto &polygon : currentViewBounds) {
                    hashRing(polygon.positions);
                    std::hash_combine(visibleTileHash, polygon.holes.size());
                    for (const auto &hole : polygon.holes) hashRing(hole);
                }
            }
        } else {
            std::hash_combine(visibleTileHash, quantizeHashValue(width, pixelHashScale));
            std::hash_combine(visibleTileHash, quantizeHashValue(height, pixelHashScale));
            std::hash_combine(visibleTileHash, quantizeHashValue(verticalFov, cameraValueHashScale));
            std::hash_combine(visibleTileHash, quantizeHashValue(horizontalFov, cameraValueHashScale));
            if (isPoseCameraActive) {
                const auto &cameraCartesian = *cameraPosition;
                std::hash_combine(visibleTileHash, quantizeHashValue(cameraCartesian.x, coordinateHashScale));
                std::hash_combine(visibleTileHash, quantizeHashValue(cameraCartesian.y, coordinateHashScale));
                std::hash_combine(visibleTileHash, quantizeHashValue(cameraCartesian.z, coordinateHashScale));
                for (const auto &matrixValue : viewMatrix) {
                    std::hash_combine(visibleTileHash, quantizeHashValue(matrixValue, matrixHashScale));
                }
            }
        }

        if (lastVisibleTilesHash != visibleTileHash) {
            lastVisibleTilesHash = visibleTileHash;
            // Pose leaves already span all required zoom levels. Load one parent fallback (or
            // more when configured) rather than every ancestor to the globe root: once the
            // leaves are ready, deeper ancestors are never drawn. The whole pyramid stays
            // available for availability promotions and retained loaded fallbacks.
            source.onVisibleTilesChanged(layers, !isPoseCameraActive, isPoseCameraActive ? -1 : 0);
        }

        if (shouldComputeCurrentViewBounds) {
            gpc_free_polygon(&currentViewBoundsPolygon);
        }
    }
  private:
    struct PoseSelection {
        Vec3D position;
        std::vector<float> view, projection;
        float width, height, verticalFov, horizontalFov, focusAltitude, zoom;
        uint64_t terrainRevision;
    };
    mutable std::optional<PoseSelection> lastPoseSelection;
    // Terrain slopes per candidate tile (level, x, y), valid for one DEM revision.
    mutable std::unordered_map<uint64_t, std::optional<TerrainTileSlope>> slopeCache;
    mutable uint64_t slopeCacheRevision = 0;
    // Identity of the DEM provider the caches were filled from; compared only, never dereferenced.
    mutable const void *slopeCacheProvider = nullptr;
    // Highest DEM texel per candidate tile, cleared with the slope cache.
    mutable std::unordered_map<uint64_t, std::optional<double>> maxHeightCache;
    // Terrain horizon of the last pose eye; rebuilt when the eye moves or the DEM changes.
    mutable TerrainHorizon horizon;
    mutable std::optional<std::array<double, 3>> horizonEye;
    mutable uint64_t horizonRevision = 0;
    mutable const void *horizonProvider = nullptr;

    // Displaced terrain seen by a pose or orbit eye: tiles are sized from their projected footprint,
    // using the slopes and height ranges of the loaded DEM tiles.
    static bool usesTerrainFootprintSource(const Source &source, ::MapCamera3dMode cameraMode,
                                           const std::optional<::Vec3D> &cameraPosition) {
        return (cameraMode == ::MapCamera3dMode::POSE || cameraMode == ::MapCamera3dMode::ORBIT) && cameraPosition &&
               source.displacedTerrainTileSelectionEnabled;
    }
};

template <class Source> std::unique_ptr<Tiled2dMap3dTileSelection<Source>> makeDefaultTiled2dMap3dTileSelection() {
    return std::make_unique<DefaultTiled2dMap3dTileSelection<Source>>();
}

template <class Source> std::unique_ptr<Tiled2dMap3dTileSelection<Source>> makeDisplacedTerrainTiled2dMap3dTileSelection() {
    return std::make_unique<DisplacedTerrainTiled2dMap3dTileSelection<Source>>();
}
