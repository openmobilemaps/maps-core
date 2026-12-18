/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TileCacheMemory.h"
#include "TileCacheMemoryState.h"

#include <algorithm>

std::atomic<int64_t> TileCacheMemoryState::poseTileCacheBudgetBytes{192ll * 1024 * 1024};
std::atomic<int64_t> TileCacheMemoryState::poseTileCacheBytes{0};
std::atomic<uint64_t> TileCacheMemoryState::trimGeneration{0};

void TileCacheMemory::setPoseTileCacheBudget(int64_t bytes) {
    // Sources evict their oldest cached tiles on their next selection until the total fits; a larger
    // budget keeps what is cached.
    TileCacheMemoryState::poseTileCacheBudgetBytes = std::max<int64_t>(0, bytes);
}

void TileCacheMemory::trim() { TileCacheMemoryState::trimGeneration++; }
