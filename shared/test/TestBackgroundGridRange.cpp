/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BackgroundGridRange.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
// web mercator, the tile grid the background grid is meant to line up with
constexpr double MERCATOR_HALF = 20037508.34;
const BackgroundGridWorld mercator{-MERCATOR_HALF, -MERCATOR_HALF, MERCATOR_HALF, 2.0 * MERCATOR_HALF};

// a square viewport window of the given size, centred on the world origin
BackgroundGridBox centredWindow(double size) { return BackgroundGridBox{-size / 2, size / 2, -size / 2, size / 2}; }

// the target cell size that puts the continuous level at exactly `level`
double targetForLevel(double level) { return mercator.size / std::pow(2.0, level); }
} // namespace

TEST_CASE("BackgroundGridRange: cell size follows the tile grid", "[backgroundgrid]") {
    // one level finer than the closest match, so the next level's lines are already there to fade in
    const auto range = computeBackgroundGridRange(mercator, centredWindow(mercator.size / 4), targetForLevel(2), false);
    CHECK(range.level == 3);
    CHECK(range.cell == mercator.size / 8);

    // halving the target descends exactly one level, so the grid subdivides along the tile grid
    const auto deeper = computeBackgroundGridRange(mercator, centredWindow(mercator.size / 8), targetForLevel(3), false);
    CHECK(deeper.level == range.level + 1);
    CHECK(deeper.cell == range.cell / 2);
}

TEST_CASE("BackgroundGridRange: blend tracks the way to the next level", "[backgroundgrid]") {
    const auto box = centredWindow(mercator.size / 4);

    // sitting exactly on a level, the lines it just added have not faded in at all
    CHECK(computeBackgroundGridRange(mercator, box, targetForLevel(2.0), false).blend == Catch::Approx(0.0));
    CHECK(computeBackgroundGridRange(mercator, box, targetForLevel(2.5), false).blend == Catch::Approx(0.5));

    // just short of the next level they are fully there, and stay there: the level steps up and
    // the same lines start over as the tier below, so there is no jump in weight
    const auto justBefore = computeBackgroundGridRange(mercator, box, targetForLevel(2.999), false);
    const auto justAfter = computeBackgroundGridRange(mercator, box, targetForLevel(3.001), false);
    CHECK(justBefore.blend == Catch::Approx(0.999));
    CHECK(justAfter.level == justBefore.level + 1);
    CHECK(justAfter.blend == Catch::Approx(0.001));
}

TEST_CASE("BackgroundGridRange: covers the visible box", "[backgroundgrid]") {
    // deep enough that the snapping below is a small share of the range, as it is in practice
    const double target = targetForLevel(9);
    const auto box = centredWindow(mercator.size / 64);
    const auto range = computeBackgroundGridRange(mercator, box, target, false);

    const int64_t cells = (int64_t)std::llround(mercator.size / range.cell);
    const double tightMin = (box.minX - mercator.minX) / range.cell;
    const double tightMax = (box.maxX - mercator.minX) / range.cell;

    // the built range contains everything visible ...
    CHECK((double)range.x0 <= tightMin);
    CHECK((double)range.x1 >= tightMax);
    CHECK((double)range.y0 <= (box.minY - mercator.minY) / range.cell);
    CHECK((double)range.y1 >= (box.maxY - mercator.minY) / range.cell);

    // ... and no more than the snapping step beyond it on each side
    CHECK(tightMin - (double)range.x0 < BACKGROUND_GRID_REBUILD_STEP);
    CHECK((double)range.x1 - tightMax < BACKGROUND_GRID_REBUILD_STEP);
    CHECK(range.x0 >= 0);
    CHECK(range.x1 <= cells);
}

TEST_CASE("BackgroundGridRange: panning only rebuilds every few cells", "[backgroundgrid]") {
    const double target = targetForLevel(9);
    const auto base = centredWindow(mercator.size / 64);
    const auto first = computeBackgroundGridRange(mercator, base, target, false);

    const auto shiftedBy = [&](double cells) {
        const double d = cells * first.cell;
        return computeBackgroundGridRange(mercator, BackgroundGridBox{base.minX + d, base.maxX + d, base.minY, base.maxY},
                                          target, false);
    };

    // without snapping every one of these would be a fresh rebuild; now they share one range
    int32_t rebuilds = 0;
    auto current = first;
    for (int32_t i = 1; i <= BACKGROUND_GRID_REBUILD_STEP; i++) {
        const auto next = shiftedBy(i);
        if (!(next == current)) {
            rebuilds++;
            current = next;
        }
    }
    CHECK(rebuilds == 1);
}

TEST_CASE("BackgroundGridRange: clamps to the world unless x wraps", "[backgroundgrid]") {
    // a box hanging off both ends of the world
    const BackgroundGridBox overhanging{-mercator.size, mercator.size, -mercator.size, mercator.size};

    const auto clamped = computeBackgroundGridRange(mercator, overhanging, targetForLevel(2), false);
    CHECK(clamped.x0 == 0);
    CHECK(clamped.x1 == (int64_t)std::llround(mercator.size / clamped.cell));
    CHECK(clamped.y0 == 0);
    // snapping must never push the range past the world when x does not wrap
    CHECK(clamped.x1 <= (int64_t)std::llround(mercator.size / clamped.cell));

    // longitude wraps, so x may run past the world box; y is clamped either way
    const auto wrapped = computeBackgroundGridRange(mercator, overhanging, targetForLevel(2), true);
    CHECK(wrapped.x0 < 0);
    CHECK(wrapped.x1 > clamped.x1);
    CHECK(wrapped.y0 == 0);
    CHECK(wrapped.y1 == clamped.y1);
}

TEST_CASE("BackgroundGridRange: caps the lines per axis", "[backgroundgrid]") {
    // asking for cells far smaller than the visible box would need thousands of lines
    const auto range = computeBackgroundGridRange(mercator, centredWindow(mercator.size), targetForLevel(12), false);
    CHECK(range.x1 - range.x0 <= BACKGROUND_GRID_MAX_CELLS_PER_AXIS);
    CHECK(range.y1 - range.y0 <= BACKGROUND_GRID_MAX_CELLS_PER_AXIS);
    CHECK(range.level > 0);
    // a capped level is not mid-fade, it is all there is
    CHECK(range.blend == Catch::Approx(1.0));
}

TEST_CASE("BackgroundGridRange: only the cell range triggers a rebuild", "[backgroundgrid]") {
    const auto box = centredWindow(mercator.size / 4);
    const auto a = computeBackgroundGridRange(mercator, box, targetForLevel(2.0), false);
    const auto b = computeBackgroundGridRange(mercator, box, targetForLevel(2.3), false);

    // zooming within a level only moves the fade, the geometry must not be rebuilt for it
    CHECK(a.blend != Catch::Approx(b.blend));
    CHECK(a == b);

    // panning a little is likewise unchanged
    const auto offset = [](const BackgroundGridBox &b, double d) {
        return BackgroundGridBox{b.minX + d, b.maxX + d, b.minY + d, b.maxY + d};
    };
    const auto inCell = computeBackgroundGridRange(mercator, offset(box, 1000.0), targetForLevel(2.0), false);
    const auto panned = computeBackgroundGridRange(mercator, offset(box, 1001.0), targetForLevel(2.0), false);
    CHECK(inCell == panned);
}

TEST_CASE("BackgroundGridRange: snapping rounds outward on both signs", "[backgroundgrid]") {
    // longitude wrapping puts cell indices below zero, where truncating division rounds the wrong way
    CHECK(backgroundGridSnapDown(5) == 4);
    CHECK(backgroundGridSnapUp(5) == 8);
    CHECK(backgroundGridSnapDown(-5) == -8);
    CHECK(backgroundGridSnapUp(-5) == -4);
    CHECK(backgroundGridSnapDown(8) == 8);
    CHECK(backgroundGridSnapUp(8) == 8);
    CHECK(backgroundGridSnapDown(0) == 0);
}

TEST_CASE("BackgroundGridTier: a line gains one tier per level", "[backgroundgrid]") {
    // odd indices are the lines this level just added
    CHECK(backgroundGridTier(1) == 0);
    CHECK(backgroundGridTier(3) == 0);
    CHECK(backgroundGridTier(2) == 1);
    CHECK(backgroundGridTier(6) == 1);
    CHECK(backgroundGridTier(4) == 2);
    CHECK(backgroundGridTier(8) == BACKGROUND_GRID_TIERS - 1);
    // the world edge is there at every level, and negative indices (wrapped longitude) mirror
    CHECK(backgroundGridTier(0) == BACKGROUND_GRID_TIERS - 1);
    CHECK(backgroundGridTier(-2) == 1);

    // zooming in doubles every index, which is what makes a line step down exactly one tier
    for (int64_t i = 1; i < 64; i++) {
        const int32_t tier = backgroundGridTier(i);
        if (tier < BACKGROUND_GRID_TIERS - 1) {
            CHECK(backgroundGridTier(2 * i) == tier + 1);
        }
    }
}
