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

#include "Tiled2dMapTileInfo.h"
#include "Vec2D.h"
#include <cmath>

// Only locally tiled GeoJSON guarantees that the owning tile can supply a point.
// MVT tiles may be independently authored or unavailable, so keep their supplied
// points, including buffers and terminal edges, as before ownership filtering.
inline bool ownsCirclePoint(const Vec2D &point, const Tiled2dMapTileInfo &tile, bool geoJson) {
    if (!geoJson) {
        return true;
    }
    // Match geojsonvt::InternalTile::transform. Render bounds are built from a
    // float tile width and can lie inside or outside the canonical GeoJSON grid.
    constexpr double worldSize = 20037508.34 * 2.0;
    const double tileCount = std::ldexp(1.0, tile.zoomIdentifier);
    const double left = (tile.x / tileCount) * worldSize - worldSize / 2.0;
    const double right = ((tile.x + 1.0) / tileCount) * worldSize - worldSize / 2.0;
    const double top = -(tile.y / tileCount) * worldSize + worldSize / 2.0;
    const double bottom = -((tile.y + 1.0) / tileCount) * worldSize + worldSize / 2.0;
    // Interior edges have one owner; terminal edges have no successor tile.
    const bool lastColumn = tile.x == tileCount - 1.0;
    const bool lastRow = tile.y == tileCount - 1.0;
    return point.x >= left && (point.x < right || (lastColumn && point.x == right)) &&
           point.y <= top && (point.y > bottom || (lastRow && point.y == bottom));
}
