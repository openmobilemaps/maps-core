#pragma once

#include "Tiled2dMapZoomLevelInfo.h"

class Tiled2dMapZoomLevelInfoHelper {
public:
    static Tiled2dMapZoomLevelInfo make(
        const Coord &topLeft, double zoom, float tileWidthLayerSystemUnits,
        int32_t numTilesX, int32_t numTilesY, int32_t numTilesT, int32_t zoomLevelIdentifier)
    {
        const auto bounds = RectCoord(
            topLeft,
            Coord(topLeft.systemIdentifier,
                  topLeft.x + tileWidthLayerSystemUnits * numTilesX,
                  topLeft.y - tileWidthLayerSystemUnits * numTilesY, 0));

        return Tiled2dMapZoomLevelInfo(zoom, tileWidthLayerSystemUnits, numTilesX,
                                       numTilesY, numTilesT, zoomLevelIdentifier,
                                       bounds);
    }
};
