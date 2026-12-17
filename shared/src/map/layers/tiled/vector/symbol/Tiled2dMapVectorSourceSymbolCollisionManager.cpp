/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorSourceSymbolCollisionManager.h"
#include "CollisionGrid.h"
#include <cstring>

bool Tiled2dMapVectorSourceSymbolCollisionManager::collisionDetection(const std::vector<double> &vpMatrix, const Vec2I &viewportSize, float viewportRotation, bool enforceRecomputation, bool persistingPlacement, bool is3d, const Vec3D &origin, const Vec3D &cameraPosition, const float *depthBuffer, const Vec2I &depthBufferSize, const LogarithmicDepthSettings &logarithmicDepthSettings) {
    if (viewportSize.x <= 0 || viewportSize.y <= 0) return false;

    std::vector<std::string> layers;
    std::string currentSource;

    const bool placementInputsChanged = !collisionGrid || enforceRecomputation || vpMatrix != lastVpMatrix ||
        viewportSize.x != lastViewportSize.x || viewportSize.y != lastViewportSize.y ||
        viewportRotation != lastViewportRotation;
    const bool hasDepth = depthBuffer && depthBufferSize.x > 0 && depthBufferSize.y > 0;
    if (!placementInputsChanged) {
        const size_t depthCount = hasDepth ? size_t(depthBufferSize.x) * size_t(depthBufferSize.y) : 0;
        const bool depthChanged = hasDepth
            ? !depthSnapshotValid || depthCount != lastDepthBuffer.size() ||
                  depthBufferSize.x != lastDepthBufferSize.x || depthBufferSize.y != lastDepthBufferSize.y ||
                  std::memcmp(depthBuffer, lastDepthBuffer.data(), depthCount * sizeof(float)) != 0
            : lastPlacementHadDepth;
        if (!depthChanged) {
            return false;
        }
    }
    lastVpMatrix = vpMatrix;
    lastViewportSize = viewportSize;
    lastViewportRotation = viewportRotation;
    lastPlacementHadDepth = hasDepth;
    if (placementInputsChanged) {
        // The next stationary pass with depth establishes a fresh baseline.
        // Do not read or copy a viewport-sized buffer while another input already requires placement.
        depthSnapshotValid = false;
    } else {
        lastDepthBufferSize = hasDepth ? depthBufferSize : Vec2I(0, 0);
        if (hasDepth) {
            const size_t depthCount = size_t(depthBufferSize.x) * size_t(depthBufferSize.y);
            lastDepthBuffer.assign(depthBuffer, depthBuffer + depthCount);
        } else {
            lastDepthBuffer.clear();
        }
        depthSnapshotValid = true;
    }

    if (collisionGrid) {
        collisionGrid->reset(vpMatrix, viewportSize, viewportRotation, persistingPlacement, is3d, origin, cameraPosition, depthBuffer, depthBufferSize, logarithmicDepthSettings);
    } else {
        collisionGrid = std::make_shared<CollisionGrid>(vpMatrix, viewportSize, viewportRotation, persistingPlacement, is3d, origin, cameraPosition, depthBuffer, depthBufferSize, logarithmicDepthSettings);
    }

    std::vector<WeakActor<Tiled2dMapVectorSourceSymbolDataManager>> handoffs;
    if (enforceRecomputation) {
        for (const auto &[source, manager] : symbolSourceDataManagers) {
            const bool prepared = manager.syncAccess([](const auto &weakManager) {
                const auto strong = weakManager.lock();
                return strong && strong->prepareSymbolTileHandoff();
            });
            if (prepared) handoffs.push_back(manager);
        }
    }

    const auto lambda = [this, &layers](auto manager){
        if (auto strongManager = manager.lock()) {
            strongManager->collisionDetection(layers, collisionGrid);
        }
    };

    for(auto it = mapDescription->layers.rbegin(); it != mapDescription->layers.rend(); ++it) {
        auto& layer = *it;

        if (layer->getType() != VectorLayerType::symbol) {
            continue;
        }
        if (layer->source != currentSource) {
            if (!currentSource.empty()) {
                symbolSourceDataManagers.at(currentSource).syncAccess(lambda);
            }
            layers.clear();
            currentSource = layer->source;
        }
        layers.push_back(layer->identifier);
    }
    
    if (!currentSource.empty()) {
        symbolSourceDataManagers.at(currentSource).syncAccess(lambda);
    }
    for (const auto &manager : handoffs) {
        manager.syncAccess([](const auto &weakManager) {
            if (const auto strong = weakManager.lock()) strong->publishSymbolTileHandoff();
        });
    }
    collisionGrid->clear();
    return true;
}
