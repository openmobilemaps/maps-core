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

#include "Coord.h"
#include "PolygonCoord.h"
#include "RectCoord.h"
#include <algorithm>
#include <cmath>
#include <vector>

/**
 * Axis-aligned rectangle algebra for tile masks. Tiles are axis-aligned rectangles in the layer system,
 * so the part of a tile that finer tiles do not cover is a set of rectangles. Subtracting the covered
 * rectangles of the overlapping tiles costs time in proportion to those few tiles, while a general
 * polygon clip against the union of all covered tiles grows with every tile.
 */
struct TileMaskRect {
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;

    static TileMaskRect fromBounds(const ::RectCoord &bounds) {
        return {std::min(bounds.topLeft.x, bounds.bottomRight.x), std::min(bounds.topLeft.y, bounds.bottomRight.y),
                std::max(bounds.topLeft.x, bounds.bottomRight.x), std::max(bounds.topLeft.y, bounds.bottomRight.y)};
    }

    double width() const { return maxX - minX; }
    double height() const { return maxY - minY; }

    /** Overlap of more than `epsilon` in both directions; touching edges do not overlap. */
    bool overlaps(const TileMaskRect &other, double epsilon) const {
        return std::min(maxX, other.maxX) - std::max(minX, other.minX) > epsilon &&
               std::min(maxY, other.maxY) - std::max(minY, other.minY) > epsilon;
    }

    /** Closed ring, like the tile bounds of Tiled2dMapSource. */
    ::PolygonCoord toPolygon(int32_t systemIdentifier) const {
        return ::PolygonCoord({Coord(systemIdentifier, minX, maxY, 0.0), Coord(systemIdentifier, maxX, maxY, 0.0),
                               Coord(systemIdentifier, maxX, minY, 0.0), Coord(systemIdentifier, minX, minY, 0.0),
                               Coord(systemIdentifier, minX, maxY, 0.0)},
                              {});
    }
};

namespace TileMaskRects {

/**
 * Tile bounds of different levels are computed separately and can differ by rounding; overlaps and
 * pieces thinner than this fraction of the tile size are ignored.
 */
inline double epsilonFor(const TileMaskRect &rect) { return 1e-6 * std::min(rect.width(), rect.height()); }

/** Appends the parts of `rect` outside `hole` (at most four bands) to `out`. */
inline void subtract(const TileMaskRect &rect, const TileMaskRect &hole, double epsilon, std::vector<TileMaskRect> &out) {
    if (!rect.overlaps(hole, epsilon)) {
        out.push_back(rect);
        return;
    }
    const double innerMinY = std::max(rect.minY, hole.minY);
    const double innerMaxY = std::min(rect.maxY, hole.maxY);
    if (innerMinY - rect.minY > epsilon) {
        out.push_back({rect.minX, rect.minY, rect.maxX, innerMinY});
    }
    if (rect.maxY - innerMaxY > epsilon) {
        out.push_back({rect.minX, innerMaxY, rect.maxX, rect.maxY});
    }
    if (hole.minX - rect.minX > epsilon) {
        out.push_back({rect.minX, innerMinY, hole.minX, innerMaxY});
    }
    if (rect.maxX - hole.maxX > epsilon) {
        out.push_back({hole.maxX, innerMinY, rect.maxX, innerMaxY});
    }
}

/** Joins rectangles that share a full edge, so a tile with a few covered corners keeps few pieces. */
inline void merge(std::vector<TileMaskRect> &rects, double epsilon) {
    auto near = [epsilon](double a, double b) { return std::abs(a - b) <= epsilon; };
    bool merged = true;
    while (merged && rects.size() > 1) {
        merged = false;
        for (size_t i = 0; i < rects.size() && !merged; ++i) {
            for (size_t j = i + 1; j < rects.size(); ++j) {
                auto &a = rects[i];
                const auto &b = rects[j];
                const bool sameColumn = near(a.minX, b.minX) && near(a.maxX, b.maxX);
                const bool sameRow = near(a.minY, b.minY) && near(a.maxY, b.maxY);
                if (sameColumn && (near(a.maxY, b.minY) || near(b.maxY, a.minY))) {
                    a.minY = std::min(a.minY, b.minY);
                    a.maxY = std::max(a.maxY, b.maxY);
                } else if (sameRow && (near(a.maxX, b.minX) || near(b.maxX, a.minX))) {
                    a.minX = std::min(a.minX, b.minX);
                    a.maxX = std::max(a.maxX, b.maxX);
                } else {
                    continue;
                }
                rects.erase(rects.begin() + static_cast<std::ptrdiff_t>(j));
                merged = true;
                break;
            }
        }
    }
}

/** The parts of `rect` that none of `covered` overlaps, merged along shared edges. */
inline std::vector<TileMaskRect> uncovered(const TileMaskRect &rect, const std::vector<TileMaskRect> &covered) {
    const double epsilon = epsilonFor(rect);
    std::vector<TileMaskRect> pieces{rect};
    std::vector<TileMaskRect> next;
    for (const auto &hole : covered) {
        if (!rect.overlaps(hole, epsilon)) {
            continue;
        }
        next.clear();
        for (const auto &piece : pieces) {
            subtract(piece, hole, epsilon, next);
        }
        pieces.swap(next);
        if (pieces.empty()) {
            break;
        }
    }
    merge(pieces, epsilon);
    return pieces;
}

} // namespace TileMaskRects
