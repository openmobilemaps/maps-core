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

#include <algorithm>
#include <cmath>
#include <cstdint>

// Without terrain, 3D tile geometry is only subdivided so its chords follow the sphere. A chord over the
// angle phi lies phi^2 / 8 radii below the surface. Seen at a scale where the tile is `tilePixels` long,
// n segments across a tile spanning theta radians keep that error below SPHERE_CHORD_MAX_ERROR_PIXELS
// when n >= sqrt(tilePixels * theta / (8 * error)). This holds at the horizon as well: along the limb
// the tile is not foreshortened.
#define SPHERE_CHORD_MAX_ERROR_PIXELS 0.5

// Screen size assumed when the viewport is not known yet.
#define SPHERE_FALLBACK_VIEWPORT_PIXELS 1024.0

// Upper bound for the on-screen length of a tile, independent of the camera. The 3D tile selection
// accepts a tile once a quarter of it projects to at most a quarter of half the shorter viewport side
// divided by zoomLevelScaleFactor, along its longer axis 1.5 times that: the tile is at most
// 0.75 * min(viewport) / zoomLevelScaleFactor long. Coarser fallback and kept levels can be twice as
// large; tiles of the finest source level are additionally magnified when the camera zooms beyond it.
inline double sphereTileScreenPixels(double viewportMinPixels, double zoomLevelScaleFactor, double overzoomMagnification) {
    const double viewport = viewportMinPixels > 0.0 ? viewportMinPixels : SPHERE_FALLBACK_VIEWPORT_PIXELS;
    const double scale = zoomLevelScaleFactor > 0.0 ? zoomLevelScaleFactor : 1.0;
    return 2.0 * 0.75 * viewport / scale * std::max(overzoomMagnification, 1.0);
}

// Subdivision factor (2^factor segments per edge) that undisplaced geometry spanning `angle` radians
// needs on the sphere when seen at most `tilePixels` long, at most `maxFactor`.
inline int32_t sphereSubdivisionFactor(double angle, int32_t maxFactor, double tilePixels) {
    if (!(angle > 0.0)) {
        return 0;
    }
    const double segments = std::sqrt(tilePixels * angle / (8.0 * SPHERE_CHORD_MAX_ERROR_PIXELS));
    return std::clamp(static_cast<int32_t>(std::ceil(std::log2(std::max(segments, 1.0)))), 0, maxFactor);
}
