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

#include <cstdint>

enum class Tiled2dMapTileFadeDebugRole {
    Normal,
    FallbackBackup,
    PendingCrossfade,
    CurrentCrossfade,
    FallbackCrossfade,
};

struct Tiled2dMapTileFadeInfo {
    float startAlpha = 1.0f;
    float targetAlpha = 1.0f;
    int64_t startTimeMillis = 0;
    int64_t durationMillis = 0;
    bool useBaseOverlayAlpha = false;
    float baseStartAlpha = 1.0f;
    float baseTargetAlpha = 1.0f;
    float overlayStartAlpha = 0.0f;
    float overlayTargetAlpha = 0.0f;
    Tiled2dMapTileFadeDebugRole debugRole = Tiled2dMapTileFadeDebugRole::Normal;
    int32_t debugCurrentZoomLevelIdentifier = -1;

    bool operator==(const Tiled2dMapTileFadeInfo &other) const {
        return startAlpha == other.startAlpha &&
               targetAlpha == other.targetAlpha &&
               startTimeMillis == other.startTimeMillis &&
               durationMillis == other.durationMillis &&
               useBaseOverlayAlpha == other.useBaseOverlayAlpha &&
               baseStartAlpha == other.baseStartAlpha &&
               baseTargetAlpha == other.baseTargetAlpha &&
               overlayStartAlpha == other.overlayStartAlpha &&
               overlayTargetAlpha == other.overlayTargetAlpha &&
               debugRole == other.debugRole &&
               debugCurrentZoomLevelIdentifier == other.debugCurrentZoomLevelIdentifier;
    }

    bool operator!=(const Tiled2dMapTileFadeInfo &other) const {
        return !(*this == other);
    }
};
