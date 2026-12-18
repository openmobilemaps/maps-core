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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

/** The world box the grid subdivides; size is its extent in x, which one level halves. */
struct BackgroundGridWorld {
    double minX;
    double minY;
    double maxY;
    double size;
};

struct BackgroundGridBox {
    double minX;
    double maxX;
    double minY;
    double maxY;
};

/** Cell indices covering the visible box, counted from the world's min corner. */
struct BackgroundGridRange {
    int32_t level;
    double cell;
    int64_t x0;
    int64_t x1;
    int64_t y0;
    int64_t y1;
    /**
     * How far the newest lines of this level have faded in, 0..1. Reaches 1 exactly when zooming
     * in one more level, at which point they become the previous tier. Deliberately not part of
     * operator==: it changes continuously, while the geometry only changes with the cell range.
     */
    double blend;

    bool operator==(const BackgroundGridRange &o) const {
        return level == o.level && x0 == o.x0 && x1 == o.x1 && y0 == o.y0 && y1 == o.y1;
    }
};

constexpr int32_t BACKGROUND_GRID_MAX_LEVEL = 22;
/** Upper bound on the grid lines per axis, so a viewport covering most of the world stays cheap. */
constexpr int64_t BACKGROUND_GRID_MAX_CELLS_PER_AXIS = 32;
/** Number of styles the grid draws with; a line's tier is how many levels it has already existed. */
constexpr int32_t BACKGROUND_GRID_TIERS = 4;
/**
 * The built cell range is snapped outward to a multiple of this, so panning rebuilds the geometry
 * every few cells instead of every single one. Costs a few extra lines, saves most of the rebuilds.
 */
constexpr int64_t BACKGROUND_GRID_REBUILD_STEP = 4;

/** Integer division rounding towards minus infinity; cell indices go negative where x wraps. */
inline int64_t backgroundGridFloorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

inline int64_t backgroundGridSnapDown(int64_t v) {
    return backgroundGridFloorDiv(v, BACKGROUND_GRID_REBUILD_STEP) * BACKGROUND_GRID_REBUILD_STEP;
}

inline int64_t backgroundGridSnapUp(int64_t v) { return -backgroundGridSnapDown(-v); }

/**
 * How many levels the line at this cell index has existed for, capped at the last tier. Halving
 * the cell size doubles every index, so a line's tier grows by exactly one per level: what fades
 * in as the newest tier becomes the next tier down when zooming in further, and never jumps.
 */
inline int32_t backgroundGridTier(int64_t index) {
    uint64_t i = (uint64_t)std::llabs(index);
    if (i == 0) {
        return BACKGROUND_GRID_TIERS - 1; // the world edge exists at every level
    }
    int32_t tier = 0;
    while ((i & 1u) == 0 && tier < BACKGROUND_GRID_TIERS - 1) {
        i >>= 1;
        tier++;
    }
    return tier;
}

/**
 * Picks the level whose cells are still about targetCell wide and stay within the per-axis cell
 * cap, and returns the cell indices covering the visible box at that level.
 *
 * The level is deliberately one finer than the closest match, so the lines that the next level
 * adds are already in the geometry and can be faded in over the zoom range (see blend) rather
 * than appearing at once.
 *
 * With wrapX the x indices are left unclamped, for a system whose x axis wraps (longitude).
 */
inline BackgroundGridRange computeBackgroundGridRange(const BackgroundGridWorld &world, const BackgroundGridBox &visible,
                                                      double targetCell, bool wrapX) {
    const double continuousLevel = std::log2(world.size / targetCell);
    const int32_t finestLevel = std::clamp((int32_t)std::floor(continuousLevel) + 1, 0, BACKGROUND_GRID_MAX_LEVEL);
    int32_t level = finestLevel;

    while (true) {
        const double cell = world.size / std::pow(2.0, level);
        int64_t x0 = (int64_t)std::floor((visible.minX - world.minX) / cell);
        int64_t x1 = (int64_t)std::ceil((visible.maxX - world.minX) / cell);
        if (!wrapX) {
            x0 = std::max((int64_t)0, x0);
            x1 = std::min((int64_t)std::llround(world.size / cell), x1);
        }
        int64_t y0 = std::max((int64_t)0, (int64_t)std::floor((visible.minY - world.minY) / cell));
        int64_t y1 = std::min((int64_t)std::ceil((world.maxY - world.minY) / cell),
                              (int64_t)std::ceil((visible.maxY - world.minY) / cell));

        if (level == 0 || (x1 - x0 <= BACKGROUND_GRID_MAX_CELLS_PER_AXIS && y1 - y0 <= BACKGROUND_GRID_MAX_CELLS_PER_AXIS)) {
            // a level the caps forced upon us is not mid-fade, it is all there is: show it fully
            const double blend =
                    level == finestLevel ? std::clamp(continuousLevel - std::floor(continuousLevel), 0.0, 1.0) : 1.0;

            // Snapped after the cap, not before: the few extra cells are cheaper than losing a
            // level, and they only appear where the visible box is not already world-sized.
            const int64_t cellsX = (int64_t)std::llround(world.size / cell);
            const int64_t cellsY = (int64_t)std::ceil((world.maxY - world.minY) / cell);
            x0 = backgroundGridSnapDown(x0);
            x1 = backgroundGridSnapUp(x1);
            if (!wrapX) {
                x0 = std::max((int64_t)0, x0);
                x1 = std::min(cellsX, x1);
            }
            y0 = std::max((int64_t)0, backgroundGridSnapDown(y0));
            y1 = std::min(cellsY, backgroundGridSnapUp(y1));

            return BackgroundGridRange{level, cell, x0, x1, y0, y1, blend};
        }
        level--;
    }
}
