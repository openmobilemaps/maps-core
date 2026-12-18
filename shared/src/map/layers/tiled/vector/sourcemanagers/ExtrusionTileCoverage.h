#pragma once

#include "Tiled2dMapTileInfo.h"
#include <algorithm>
#include <unordered_set>
#include <vector>

// Raised geometry cannot use the ground stencil. Keep a visible coarse tile's
// complete extrusion coverage until the source retires it, then reveal its children.
inline std::unordered_set<Tiled2dMapTileInfo>
selectExtrusionTileCoverage(const std::unordered_set<Tiled2dMapTileInfo> &visibleTiles) {
    std::vector<Tiled2dMapTileInfo> ordered(visibleTiles.begin(), visibleTiles.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) {
        return a.zoomIdentifier < b.zoomIdentifier;
    });
    std::unordered_set<Tiled2dMapTileInfo> selected;
    for (const auto &tile : ordered) {
        const auto &bounds = tile.bounds;
        const bool covered = std::any_of(selected.begin(), selected.end(), [&](const auto &parent) {
            if (parent.zoomIdentifier >= tile.zoomIdentifier || parent.t != tile.t ||
                parent.bounds.topLeft.systemIdentifier != bounds.topLeft.systemIdentifier) return false;
            const auto &p = parent.bounds;
            return std::min(p.topLeft.x, p.bottomRight.x) <= std::min(bounds.topLeft.x, bounds.bottomRight.x) &&
                   std::max(p.topLeft.x, p.bottomRight.x) >= std::max(bounds.topLeft.x, bounds.bottomRight.x) &&
                   std::min(p.topLeft.y, p.bottomRight.y) <= std::min(bounds.topLeft.y, bounds.bottomRight.y) &&
                   std::max(p.topLeft.y, p.bottomRight.y) >= std::max(bounds.topLeft.y, bounds.bottomRight.y);
        });
        if (!covered) selected.insert(tile);
    }
    return selected;
}
