/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapVectorReadyManager.h"

Tiled2dMapVectorReadyManager::Tiled2dMapVectorReadyManager(const WeakActor<Tiled2dMapSourceReadyInterface> vectorSource): vectorSource(vectorSource) {}


size_t Tiled2dMapVectorReadyManager::registerManager() {
    size_t newVal = 1 << (managerCount++);
    managerCountControlVal += newVal;
    return newVal;
}

void Tiled2dMapVectorReadyManager::didProcessData(size_t managerIndex, const Tiled2dMapVersionedTileInfo &tile, const size_t notReadyCount) {
    auto tileProcessIt = tileDataProcessCount.find(tile);
    if (tileProcessIt != tileDataProcessCount.end()) {
        tileProcessIt->second |= managerIndex;
    } else if (managerCount == 1 && notReadyCount == 0) {
        vectorSource.message(MFN(&Tiled2dMapSourceReadyInterface::setTileReady), tile);
        return;
    } else {
        tileProcessIt = tileDataProcessCount.insert({tile, managerIndex}).first;
    }
    if (notReadyCount != 0) {
        auto tileIt = tileNotReadyCount.find(tile);
        if (tileIt != tileNotReadyCount.end()) {
            tileIt->second += notReadyCount;
        } else {
            tileNotReadyCount.insert({tile, notReadyCount});
        }
    }
    notifyIfReady(tile);
}

void Tiled2dMapVectorReadyManager::setReady(size_t managerIndex, const Tiled2dMapVersionedTileInfo &tile, const size_t readyCount) {
    auto tileIt = tileNotReadyCount.find(tile);
    if (tileIt == tileNotReadyCount.end()) {
        return;
    }
    // never underflow: a manager may confirm more items than it announced
    tileIt->second = readyCount >= tileIt->second ? 0 : tileIt->second - readyCount;
    notifyIfReady(tile);
}

void Tiled2dMapVectorReadyManager::notifyIfReady(const Tiled2dMapVersionedTileInfo &tile) {
    // A tile is ready once every manager processed it and no announced item is outstanding. The
    // outstanding items may already have been confirmed (count 0) before the last manager reports,
    // e.g. symbol groups set up before the tile manager finds nothing to draw for the tile.
    const auto tileProcessIt = tileDataProcessCount.find(tile);
    if (tileProcessIt == tileDataProcessCount.end() || tileProcessIt->second != managerCountControlVal) {
        return;
    }
    const auto tileIt = tileNotReadyCount.find(tile);
    if (tileIt != tileNotReadyCount.end() && tileIt->second != 0) {
        return;
    }
    if (tileIt != tileNotReadyCount.end()) {
        tileNotReadyCount.erase(tileIt);
    }
    tileDataProcessCount.erase(tileProcessIt);
    vectorSource.message(MFN(&Tiled2dMapSourceReadyInterface::setTileReady), tile);
}

void Tiled2dMapVectorReadyManager::remove(const std::unordered_set<Tiled2dMapVersionedTileInfo> &tilesToRemove) {
    for (const auto &tile: tilesToRemove) {
        auto tileIt = tileNotReadyCount.find(tile);
        if (tileIt != tileNotReadyCount.end()){
            tileNotReadyCount.erase(tileIt);
        }
        auto tileProcessIt = tileDataProcessCount.find(tile);
        if (tileProcessIt != tileDataProcessCount.end()) {
            tileDataProcessCount.erase(tileProcessIt);
        }
    }
}
