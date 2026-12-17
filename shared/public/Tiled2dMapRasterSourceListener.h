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

#include "Tiled2dMapRasterTileInfo.h"
#include "VectorSet.h"
#include "RectCoord.h"
#include <string>
#include <vector>

class Tiled2dMapRasterSourceListener {
public:
    virtual void onTilesUpdated(const std::string &layerName, VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos) = 0;
    // Bounds of the selected tiles that are still loading (not loaded, not failed). Elevation sources
    // forward them to the height field, see TerrainHeightField::setLoadingTiles.
    virtual void onLoadingTilesUpdated(const std::string &layerName, std::vector<::RectCoord> loadingTileBounds) {}
};
