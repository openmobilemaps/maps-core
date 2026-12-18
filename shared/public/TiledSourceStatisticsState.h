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

#include "TiledSourceStatistics.h"

#include <functional>
#include <vector>

// Process-wide tile statistics of the live tiled sources (see tiled_source_statistics.djinni).
// Reporting is a no-op while disabled. Enabling asks every registered source to report again.
class TiledSourceStatisticsState {
  public:
    static void setEnabled(bool enabled);
    static bool enabled();
    static void report(const void *source, TiledSourceStatistics statistics);
    // `republish` must be safe to call from any thread, e.g. by messaging the source's actor.
    static void registerSource(const void *source, std::function<void()> republish);
    // Drops the source's statistics but keeps its registration, e.g. while its layer is detached.
    static void clear(const void *source);
    static void remove(const void *source);
    static std::vector<TiledSourceStatistics> all();
};
