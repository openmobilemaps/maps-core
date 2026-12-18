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

#include <atomic>
#include <cstdint>

// Process-wide state behind TileCacheMemory (see tiled_layer.djinni). Tile sources run on their own
// actors, so they read it lock-free and apply a trim or a smaller budget on their next selection.
// Defined once in TileCacheMemory.cpp, so libraries that instantiate tile sources share one copy.
struct TileCacheMemoryState {
    // Budget for the pose tile caches of all sources together.
    static std::atomic<int64_t> poseTileCacheBudgetBytes;
    // Bytes currently held by the pose tile caches of all sources.
    static std::atomic<int64_t> poseTileCacheBytes;
    static std::atomic<uint64_t> trimGeneration;
};
