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

#include "RasterDemEncoding.h"
#include "VectorMapSourceDescription.h"

// "raster-dem" source following the MapLibre style spec.
struct RasterDemVectorMapSourceDescription : public VectorMapSourceDescription {
    RasterDemEncoding encoding;

    RasterDemVectorMapSourceDescription(std::string identifier,
                                        std::string url,
                                        int minZoom,
                                        int maxZoom,
                                        std::optional<::RectCoord> bounds,
                                        std::optional<float> zoomLevelScaleFactor,
                                        std::optional<bool> adaptScaleToScreen,
                                        std::optional<int> numDrawPreviousLayers,
                                        std::optional<bool> underzoom,
                                        std::optional<bool> overzoom,
                                        std::optional<std::vector<int>> levels,
                                        std::optional<int32_t> coordinateReferenceSystem,
                                        RasterDemEncoding encoding)
        : VectorMapSourceDescription(identifier, url, minZoom, maxZoom, bounds, zoomLevelScaleFactor, adaptScaleToScreen,
                                     numDrawPreviousLayers, underzoom, overzoom, std::nullopt, std::nullopt, levels,
                                     coordinateReferenceSystem)
        , encoding(encoding) {}
};

// Root-level "terrain" object of the style; activates the referenced
// raster-dem source for terrain-aware rendering.
struct TerrainDescription {
    std::string source;
    double exaggeration;

    TerrainDescription(std::string source, double exaggeration)
        : source(std::move(source))
        , exaggeration(exaggeration) {}
};
