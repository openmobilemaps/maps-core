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

#include "Actor.h"
#include "Tiled2dMapVectorSourceSymbolDataManager.h"

class Tiled2dMapVectorSourceSymbolCollisionManager: public ActorObject {

public:
    Tiled2dMapVectorSourceSymbolCollisionManager(const std::unordered_map<std::string, WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> &symbolSourceDataManagers,
                                                 std::shared_ptr<VectorMapDescription> mapDescription): symbolSourceDataManagers(symbolSourceDataManagers), mapDescription(mapDescription)  {};
    // Returns true when symbol placement was recomputed.
    bool collisionDetection(const std::vector<double> &vpMatrix, const Vec2I &viewportSize, float viewportRotation, bool enforceRecomputation, bool persistingPlacement, bool is3d, const Vec3D &origin, const Vec3D &cameraPosition, const float *depthBuffer = nullptr, const Vec2I &depthBufferSize = Vec2I(0, 0), const LogarithmicDepthSettings &logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0));
private:
    std::unordered_map<std::string, WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> symbolSourceDataManagers;
    std::shared_ptr<VectorMapDescription> mapDescription;
    std::vector<double> lastVpMatrix;
    Vec2I lastViewportSize = Vec2I(0, 0);
    float lastViewportRotation = 0.0f;
    Vec2I lastDepthBufferSize = Vec2I(0, 0);
    std::vector<float> lastDepthBuffer;
    bool depthSnapshotValid = false;
    bool lastPlacementHadDepth = false;
    std::shared_ptr<CollisionGrid> collisionGrid;
};
