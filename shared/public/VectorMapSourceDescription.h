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

#include "GeoJsonTypes.h"
#include "TavIndex.h"
#include "RectCoord.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "Tiled2dMapZoomInfo.h"
#include "Tiled2dMapZoomInfoOverridesHelper.h"
#include "VectorLayerDescription.h"

// A region that goes deeper than the source does elsewhere.
//
// The source's own maxZoom is what exists everywhere; each of these extends that to `maxZoom`
// inside `bounds`. So "the world to z13, Switzerland to z17" is maxZoom 13 on the source plus one
// region with maxZoom 17. Regions only ever add coverage - a tile at or below the source's maxZoom
// is available regardless of them.
struct VectorMapSourceAvailability {
    int maxZoom;
    ::RectCoord bounds;

    VectorMapSourceAvailability(int maxZoom, const ::RectCoord &bounds)
        : maxZoom(maxZoom)
        , bounds(bounds) {}
};

class VectorMapSourceDescription {
public:
    std::string identifier;
    std::string vectorUrl;
    int minZoom;
    int maxZoom;
    std::optional<::RectCoord> bounds;
    std::optional<bool> adaptScaleToScreen;
    std::optional<int> numDrawPreviousLayers;
    std::optional<float> zoomLevelScaleFactor;
    std::optional<bool> underzoom;
    std::optional<bool> overzoom;
    std::optional<bool> forceDrawPreviousLayers;
    std::optional<bool> crossfadeDrawPreviousLayers;
    std::optional<std::vector<int>> levels;
    std::optional<int32_t> coordinateReferenceSystem;
    // Optional; empty means "every tile in the zoom range exists".
    std::vector<VectorMapSourceAvailability> availability;
    // Set when the source declared an "availabilityUrl" and that file loaded and parsed. Exact,
    // unlike the rectangles above, so it takes precedence over them where both are present.
    std::shared_ptr<TavIndex> availabilityIndex;

    VectorMapSourceDescription(std::string identifier,
                               std::string vectorUrl,
                               int minZoom,
                               int maxZoom,
                               std::optional<::RectCoord> bounds,
                               std::optional<float> zoomLevelScaleFactor,
                               std::optional<bool> adaptScaleToScreen,
                               std::optional<int> numDrawPreviousLayers,
                               std::optional<bool> underzoom,
                               std::optional<bool> overzoom,
                               std::optional<bool> forceDrawPreviousLayers,
                               std::optional<bool> crossfadeDrawPreviousLayers,
                               std::optional<std::vector<int>> levels,
                               std::optional<int32_t> coordinateReferenceSystem) :
            identifier(identifier), vectorUrl(vectorUrl), minZoom(minZoom), maxZoom(maxZoom), bounds(bounds),
            adaptScaleToScreen(adaptScaleToScreen), numDrawPreviousLayers(numDrawPreviousLayers),
            zoomLevelScaleFactor(zoomLevelScaleFactor), underzoom(underzoom), overzoom(overzoom),
            forceDrawPreviousLayers(forceDrawPreviousLayers), crossfadeDrawPreviousLayers(crossfadeDrawPreviousLayers),
            levels(levels), coordinateReferenceSystem(coordinateReferenceSystem) {}

    virtual Tiled2dMapZoomInfo getZoomInfo(bool is3d) const {
        return Tiled2dMapZoomInfo(
                zoomLevelScaleFactor ? *zoomLevelScaleFactor : (is3d ? 0.75 : 1.0),
                numDrawPreviousLayers ? *numDrawPreviousLayers : 0,
                0,
                adaptScaleToScreen ? *adaptScaleToScreen : false,
                true,
                underzoom ? *underzoom : false,
                overzoom ? *overzoom : true);
    };

    // Zoom info after applying the layer's overrides.
    virtual Tiled2dMapZoomInfo getEffectiveZoomInfo(bool is3d, const std::optional<Tiled2dMapZoomInfoOverrides> &overrides) const {
        return Tiled2dMapZoomInfoOverridesHelper::apply(getZoomInfo(is3d), overrides);
    }

		std::vector<int> getZoomLevels() {
				if(levels) {
						return *levels;
				} else {
						// Availability regions extend past the source's own maxZoom, so the pyramid has to
						// reach them - tile selection never considers a level the config does not list.
						return Tiled2dMapVectorLayerConfig::generateLevelsFromMinMax(minZoom, getDeepestZoom());
				}
		}

		// The deepest zoom available anywhere: the source's own maxZoom, or deeper where a region or
		// an availability file says so. A source that declares less than its availability reaches
		// would otherwise never select those levels, and never draw them.
		int getDeepestZoom() const {
				int deepest = maxZoom;
				for (const auto &region : availability) {
						deepest = std::max(deepest, region.maxZoom);
				}
				if (availabilityIndex) {
						deepest = std::max(deepest, availabilityIndex->maxZoom());
				}
				return deepest;
		}
};

struct SpriteSourceDescription {
    std::string identifier;
    std::string baseUrl;

    SpriteSourceDescription(std::string identifier, std::string baseUrl)
        : identifier(identifier)
        , baseUrl(baseUrl) {}
};

struct RasterDemVectorMapSourceDescription;
struct TerrainDescription;

class VectorMapDescription {
public:
    std::string identifier;
    std::vector<std::shared_ptr<VectorMapSourceDescription>> vectorSources;
    std::vector<std::shared_ptr<VectorLayerDescription>> layers;
    std::vector<SpriteSourceDescription> sprites;
    std::map<std::string, std::shared_ptr<GeoJSONVTInterface>> geoJsonSources;
    bool persistingSymbolPlacement;
    std::optional<bool> use3xSprites;
    std::map<std::string, std::shared_ptr<RasterDemVectorMapSourceDescription>> rasterDemSources;
    std::shared_ptr<TerrainDescription> terrain;
    std::optional<std::string> glyphsUrl;

    VectorMapDescription(std::string identifier,
                         std::vector<std::shared_ptr<VectorMapSourceDescription>> vectorSources,
                         std::vector<std::shared_ptr<VectorLayerDescription>> layers,
                         std::vector<SpriteSourceDescription> sprites,
                         std::map<std::string, std::shared_ptr<GeoJSONVTInterface>> geoJsonSources,
                         bool persistingSymbolPlacement,
                         std::optional<bool> use3xSprites,
                         std::map<std::string, std::shared_ptr<RasterDemVectorMapSourceDescription>> rasterDemSources = {},
                         std::shared_ptr<TerrainDescription> terrain = nullptr,
                         std::optional<std::string> glyphsUrl = std::nullopt)
        : identifier(std::move(identifier))
        , vectorSources(std::move(vectorSources))
        , layers(std::move(layers))
        , sprites(std::move(sprites))
        , geoJsonSources(std::move(geoJsonSources))
        , persistingSymbolPlacement(persistingSymbolPlacement)
        , use3xSprites(use3xSprites)
        , rasterDemSources(std::move(rasterDemSources))
        , terrain(std::move(terrain))
        , glyphsUrl(std::move(glyphsUrl)) {}
};
