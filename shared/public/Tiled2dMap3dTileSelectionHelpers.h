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

#include "RectCoord.h"
#include "Tiled2dMapTileInfo.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdint>
#include <functional>
#include <vector>

struct VisibleTileCandidate {
    int x;
    int y;
    int levelIndex;
    bool operator==(const VisibleTileCandidate &other) const {
        return x == other.x && y == other.y && levelIndex == other.levelIndex;
    }
};

namespace std {
template <> struct hash<VisibleTileCandidate> {
    size_t operator()(const VisibleTileCandidate &candidate) const {
        size_t h1 = hash<int>()(candidate.x);
        size_t h2 = hash<int>()(candidate.y);
        size_t h3 = hash<int>()(candidate.levelIndex);

        // Combine hashes using a simple combining function, based on the one from Boost library
        return h1 ^ (h2 << 1) ^ (h3 << 2);
    }
};
} // namespace std

// Permit a small anisotropy budget at oblique angles, with bounded loss in the longer
// projected direction. Equal axes keep their original LOD; refinement and crossfading
// use this same metric so their level transitions agree.
static double terrainScreenPrecisionMetric(double xLengthPx, double yLengthPx, double thresholdPx) {
    constexpr double maxAnisotropy = 1.5;
    if (!std::isfinite(xLengthPx) || !std::isfinite(yLengthPx) || !std::isfinite(thresholdPx) || thresholdPx <= 0.0) {
        // Invalid projections must not make a tile appear sufficiently detailed.
        return std::numeric_limits<double>::infinity();
    }
    const double shorter = std::min(xLengthPx, yLengthPx);
    const double longer = std::max(xLengthPx, yLengthPx);
    return std::max(shorter, longer / maxAnisotropy) / thresholdPx;
}

// Upper bound on screen pixels per unit of 3D displacement at unit view depth. For
// perspective division the longest derivative is sqrt(1 + (x/z)^2 + (y/z)^2);
// the viewport corners bound both ratios, including an off-centre projection.
inline double perspectivePixelStretchBound(const std::vector<float> &p, double width, double height) {
    if (p.size() != 16 || p[0] <= 0 || p[5] <= 0 || p[1] != 0 || p[4] != 0 ||
        p[3] != 0 || p[7] != 0 || p[11] != -1 || p[12] != 0 || p[13] != 0 || p[15] != 0) {
        return std::numeric_limits<double>::infinity();
    }
    const double maxX = (1.0 + std::abs(p[8])) / p[0];
    const double maxY = (1.0 + std::abs(p[9])) / p[5];
    return 0.5 * std::max(width * p[0], height * p[5]) * std::sqrt(1.0 + maxX * maxX + maxY * maxY);
}

// Detail scale of the directional raster split: the zoom level scale factor without its tile size part,
// which the texel length already contains. A factor below 1 asks for less detail than one texel per pixel.
inline double rasterDirectionalDetailScale(double zoomLevelScaleFactor, double tileSizeZoomScale) {
    if (!(tileSizeZoomScale > 0.0) || !std::isfinite(tileSizeZoomScale)) {
        tileSizeZoomScale = 1.0;
    }
    const double detailScale = zoomLevelScaleFactor / tileSizeZoomScale;
    return detailScale > 0.0 && std::isfinite(detailScale) ? detailScale : 1.0;
}

static int64_t quantizeHashValue(double value, double scale = 1000.0) { return static_cast<int64_t>(std::llround(value * scale)); }

/// True when none of this tile's four children exist, so refining past it can only produce tiles
/// that cannot load. The 3d selectors emit leaves and then derive their parent fallback layers from
/// those leaves, so a quad whose children are all dropped leaves its ground with no tile at any
/// level. Stopping the walk here instead makes this tile the leaf - the deepest one that exists.
///
/// Halving the bounds in topLeft->bottomRight order matches child index order whichever way the
/// axes run, so a synthesised child lines up with the real tile at that position.
/// `isUnavailable` is supplied by the caller because only the selectors are friends of the source.
template <typename IsUnavailable>
static bool hasNoAvailableChildren(const Tiled2dMapTileInfo &tile, const IsUnavailable &isUnavailable) {
    const auto &b = tile.bounds;
    const int32_t system = b.topLeft.systemIdentifier;
    const double xm = 0.5 * (b.topLeft.x + b.bottomRight.x);
    const double ym = 0.5 * (b.topLeft.y + b.bottomRight.y);

    for (int j = 0; j < 2; j++) {
        for (int i = 0; i < 2; i++) {
            const RectCoord childBounds(Coord(system, i == 0 ? b.topLeft.x : xm, j == 0 ? b.topLeft.y : ym, 0),
                                        Coord(system, i == 0 ? xm : b.bottomRight.x, j == 0 ? ym : b.bottomRight.y, 0));
            const Tiled2dMapTileInfo child(childBounds, tile.x * 2 + i, tile.y * 2 + j, tile.t, tile.zoomIdentifier + 1,
                                           tile.zoomLevel);
            if (!isUnavailable(child)) {
                return false;
            }
        }
    }
    return true;
}
