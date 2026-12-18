#pragma once

#include "Tiled2dMapRasterLayer.h"

// Draws the map's selected DEM tiles without owning a loader or elevation source.
class TerrainGeometryLayer : public Tiled2dMapRasterLayer {
public:
    explicit TerrainGeometryLayer(const std::shared_ptr<Tiled2dMapLayerConfig> &geometryConfig,
                                  bool registerToTouchHandler = true)
        : Tiled2dMapRasterLayer(geometryConfig, {}, registerToTouchHandler) {}

protected:
    bool usesTerrainTileGeometry() const override { return true; }
};
