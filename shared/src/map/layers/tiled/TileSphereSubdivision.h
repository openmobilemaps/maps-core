/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "CoordinateConversionHelperInterface.h"
#include "MapCameraInterface.h"
#include "MapInterface.h"
#include "RenderingContextInterface.h"
#include "SphereSubdivision.h"
#include "Tiled2dMapLayerConfig.h"
#include "Tiled2dMapTileInfo.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include <memory>
#include <optional>

// Layer state that is not part of its configuration.
struct TileSphereBoundOptions {
    // the zoom level scale factor set at runtime, replacing the configured one
    std::optional<double> zoomLevelScaleFactor = std::nullopt;
    // tile availability can end refinement on any level (e.g. a tile availability index)
    bool terminalOnAnyLevel = false;
};

// Largest on-screen length of a tile of `layerConfig` on zoom level `zoomIdentifier` (see
// sphereTileScreenPixels). Tiles that may be the deepest available ones are magnified up to the
// camera's maximum zoom: those of the finest level when the layer overzooms, and those of any level
// with regional availability.
inline double tileSphereScreenPixels(const std::shared_ptr<MapInterface> &mapInterface,
                                     const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig, int32_t zoomIdentifier,
                                     const TileSphereBoundOptions &options = {}) {
    double viewportMin = 0.0;
    if (const auto context = mapInterface ? mapInterface->getRenderingContext() : nullptr) {
        const auto viewport = context->getViewportSize();
        viewportMin = std::min(viewport.x, viewport.y);
    }
    double scaleFactor = options.zoomLevelScaleFactor.value_or(1.0);
    double magnification = 1.0;
    if (layerConfig) {
        const auto zoomInfo = layerConfig->getZoomInfo();
        scaleFactor = options.zoomLevelScaleFactor.value_or(zoomInfo.zoomLevelScaleFactor);
        const auto vectorConfig = std::dynamic_pointer_cast<Tiled2dMapVectorLayerConfig>(layerConfig);
        const bool terminalOnAnyLevel =
            options.terminalOnAnyLevel || (vectorConfig && vectorConfig->getHasRegionalAvailability());
        const auto camera = mapInterface ? mapInterface->getCamera() : nullptr;
        if ((zoomInfo.overzoom || terminalOnAnyLevel) && camera && camera->getMaxZoom() > 0.0) {
            const auto levels = layerConfig->getZoomLevelInfos();
            const auto finest = std::max_element(levels.begin(), levels.end(), [](const auto &a, const auto &b) {
                return a.zoomLevelIdentifier < b.zoomLevelIdentifier;
            });
            const auto own = std::find_if(levels.begin(), levels.end(),
                                          [&](const auto &level) { return level.zoomLevelIdentifier == zoomIdentifier; });
            if (terminalOnAnyLevel && own != levels.end()) {
                magnification = own->zoom / camera->getMaxZoom();
            } else if (zoomInfo.overzoom && finest != levels.end() && zoomIdentifier >= finest->zoomLevelIdentifier) {
                magnification = finest->zoom / camera->getMaxZoom();
            }
        }
    }
    return sphereTileScreenPixels(viewportMin, scaleFactor, magnification);
}

// Subdivision factor for undisplaced 3D geometry of a tile, at most `maxFactor`.
inline int32_t tileSphereSubdivisionFactor(const std::shared_ptr<MapInterface> &mapInterface,
                                           const std::shared_ptr<Tiled2dMapLayerConfig> &layerConfig,
                                           const Tiled2dMapTileInfo &tileInfo, int32_t maxFactor,
                                           const TileSphereBoundOptions &options = {}) {
    if (!mapInterface) {
        return maxFactor;
    }
    const auto bounds = mapInterface->getCoordinateConverterHelper()->convertRectToRenderSystem(tileInfo.bounds);
    return sphereSubdivisionFactor(std::abs(bounds.bottomRight.x - bounds.topLeft.x), maxFactor,
                                   tileSphereScreenPixels(mapInterface, layerConfig, tileInfo.zoomIdentifier, options));
}
