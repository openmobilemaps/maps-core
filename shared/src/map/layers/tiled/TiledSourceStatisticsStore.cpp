/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TiledSourceStatisticsStore.h"
#include "TiledSourceStatisticsState.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>

namespace {
std::atomic<bool> statisticsOn{false};
std::mutex statisticsMutex;
std::unordered_map<const void *, TiledSourceStatistics> statisticsBySource;
std::unordered_map<const void *, std::function<void()>> republishBySource;
} // namespace

void TiledSourceStatisticsState::setEnabled(bool enabled) {
    std::vector<std::function<void()>> republish;
    {
        // The flag changes under the mutex so an in-flight report cannot repopulate a cleared store.
        std::lock_guard<std::mutex> lock(statisticsMutex);
        const bool wasEnabled = statisticsOn.exchange(enabled);
        if (!enabled) {
            statisticsBySource.clear();
        } else if (!wasEnabled) {
            republish.reserve(republishBySource.size());
            for (const auto &[_, callback] : republishBySource) {
                republish.push_back(callback);
            }
        }
    }
    // Sources publish only on tile changes; ask the live ones for their current state.
    for (const auto &callback : republish) {
        callback();
    }
}

bool TiledSourceStatisticsState::enabled() { return statisticsOn.load(std::memory_order_relaxed); }

void TiledSourceStatisticsState::report(const void *source, TiledSourceStatistics statistics) {
    if (!enabled()) {
        return;
    }
    std::lock_guard<std::mutex> lock(statisticsMutex);
    if (!statisticsOn.load()) {
        return;
    }
    statisticsBySource.insert_or_assign(source, std::move(statistics));
}

void TiledSourceStatisticsState::registerSource(const void *source, std::function<void()> republish) {
    std::lock_guard<std::mutex> lock(statisticsMutex);
    republishBySource.insert_or_assign(source, std::move(republish));
}

void TiledSourceStatisticsState::clear(const void *source) {
    std::lock_guard<std::mutex> lock(statisticsMutex);
    statisticsBySource.erase(source);
}

void TiledSourceStatisticsState::remove(const void *source) {
    std::lock_guard<std::mutex> lock(statisticsMutex);
    statisticsBySource.erase(source);
    republishBySource.erase(source);
}

std::vector<TiledSourceStatistics> TiledSourceStatisticsState::all() {
    std::lock_guard<std::mutex> lock(statisticsMutex);
    std::vector<TiledSourceStatistics> result;
    result.reserve(statisticsBySource.size());
    for (const auto &[_, statistics] : statisticsBySource) {
        result.push_back(statistics);
    }
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) { return a.layerName < b.layerName; });
    return result;
}

void TiledSourceStatisticsStore::setStatisticsEnabled(bool enabled) { TiledSourceStatisticsState::setEnabled(enabled); }

std::vector<TiledSourceStatistics> TiledSourceStatisticsStore::getSourceStatistics() { return TiledSourceStatisticsState::all(); }
