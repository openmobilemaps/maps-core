/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "Vec2D.h"
#include "RectD.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

struct SymbolLineAnchor {
    size_t segmentEnd;
    double interpolation;
    bool isMidpoint;
};

inline std::vector<SymbolLineAnchor> getSymbolLineAnchors(const std::vector<Vec2D> &line, double spacing,
                                                         bool lineCenter, bool continuedLine = false) {
    double length = 0;
    for (size_t i = 1; i < line.size(); ++i) {
        length += std::hypot(line[i].x - line[i - 1].x, line[i].y - line[i - 1].y);
    }
    if (!(length > 0) || !std::isfinite(length)) {
        return {};
    }

    // A tile cut is not a short route, so it must not force a midpoint anchor.
    const bool midpointOnly = lineCenter || !(spacing > 0) || !std::isfinite(spacing) ||
                              (!continuedLine && length <= spacing);
    double nextDistance = midpointOnly ? length / 2 : continuedLine ? spacing / 2 : spacing;
    double distance = 0;
    std::vector<SymbolLineAnchor> anchors;
    for (size_t i = 1; i < line.size(); ++i) {
        const double segmentLength = std::hypot(line[i].x - line[i - 1].x, line[i].y - line[i - 1].y);
        if (segmentLength == 0) {
            continue;
        }
        const double segmentEnd = distance + segmentLength;
        while (nextDistance < segmentEnd) {
            anchors.push_back({i, (nextDistance - distance) / segmentLength, midpointOnly});
            if (midpointOnly || nextDistance + spacing <= nextDistance) {
                return anchors;
            }
            nextDistance += spacing;
        }
        distance = segmentEnd;
    }
    return anchors;
}

inline bool isSymbolAnchorInTile(const Vec2D &point, const RectD &tile) {
    const auto inside = [](double value, double start, double size) {
        return size > 0 ? value >= start && value < start + size : value <= start && value > start + size;
    };
    // Keep the top/left edges and exclude bottom/right, including for descending tile axes.
    return inside(point.x, tile.x, tile.width) && inside(point.y, tile.y, tile.height);
}

inline double getSymbolTileEdgeTolerance(const RectD &tile, double tileX, double tileY) {
    // Tile widths are stored as floats; multiplying them by tile indices accumulates rounding error.
    return std::max(std::abs(tile.width), std::abs(tile.height)) * std::numeric_limits<float>::epsilon() *
           (std::max(std::abs(tileX), std::abs(tileY)) + 1) * 0.5;
}

inline bool symbolLineStartsAtTileEdge(const std::vector<Vec2D> &line, const RectD &tile, double edgeTolerance = 0) {
    if (line.empty()) {
        return false;
    }
    const auto &point = line.front();
    const double epsilon = std::max(edgeTolerance, std::max(std::abs(tile.width), std::abs(tile.height)) * 1e-12);
    return std::abs(point.x - tile.x) <= epsilon || std::abs(point.x - tile.x - tile.width) <= epsilon ||
           std::abs(point.y - tile.y) <= epsilon || std::abs(point.y - tile.y - tile.height) <= epsilon;
}

inline bool symbolLineNeedsClipping(const std::vector<Vec2D> &line, const RectD &tile) {
    const double insetX = std::abs(tile.width) * 1e-12, insetY = std::abs(tile.height) * 1e-12;
    const double minX = std::min(tile.x, tile.x + tile.width) + insetX;
    const double maxX = std::max(tile.x, tile.x + tile.width) - insetX;
    const double minY = std::min(tile.y, tile.y + tile.height) + insetY;
    const double maxY = std::max(tile.y, tile.y + tile.height) - insetY;
    for (size_t i = 0; i < line.size(); ++i) {
        const auto &point = line[i];
        // Boundary snapping and duplicate removal still go through the clipper.
        if (!(point.x > minX && point.x < maxX && point.y > minY && point.y < maxY) ||
            (i > 0 && point == line[i - 1])) {
            return true;
        }
    }
    return false;
}

inline std::vector<std::vector<Vec2D>> clipSymbolLineToTile(const std::vector<Vec2D> &line, const RectD &tile) {
    const double minX = std::min(tile.x, tile.x + tile.width), maxX = std::max(tile.x, tile.x + tile.width);
    const double minY = std::min(tile.y, tile.y + tile.height), maxY = std::max(tile.y, tile.y + tile.height);
    if (!(maxX > minX && maxY > minY) || !std::isfinite(maxX - minX) || !std::isfinite(maxY - minY)) {
        return {};
    }
    std::vector<std::vector<Vec2D>> parts;
    bool connected = false;
    const auto clampToEdge = [](double value, double min, double max) {
        const double epsilon = (max - min) * 1e-12;
        if (value <= min + epsilon) {
            return min;
        }
        if (value >= max - epsilon) {
            return max;
        }
        return value;
    };
    for (size_t i = 1; i < line.size(); ++i) {
        const auto &a = line[i - 1];
        const auto &b = line[i];
        const double dx = b.x - a.x, dy = b.y - a.y;
        if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(dx) || !std::isfinite(dy)) {
            return {};
        }
        double enter = 0, exit = 1;
        const auto clipAxis = [&](double origin, double delta, double min, double max) {
            if (delta == 0) {
                return origin >= min && origin <= max;
            }
            const double t0 = (min - origin) / delta, t1 = (max - origin) / delta;
            enter = std::max(enter, std::min(t0, t1));
            exit = std::min(exit, std::max(t0, t1));
            return enter <= exit;
        };
        if (!clipAxis(a.x, dx, minX, maxX) || !clipAxis(a.y, dy, minY, maxY)) {
            connected = false;
            continue;
        }
        // Preserve untouched vertices exactly instead of subtracting and adding large coordinates.
        const Vec2D start(clampToEdge(enter == 0 ? a.x : a.x + enter * dx, minX, maxX),
                          clampToEdge(enter == 0 ? a.y : a.y + enter * dy, minY, maxY));
        const Vec2D end(clampToEdge(exit == 1 ? b.x : a.x + exit * dx, minX, maxX),
                        clampToEdge(exit == 1 ? b.y : a.y + exit * dy, minY, maxY));
        if (start == end) {
            continue;
        }
        if (!connected || parts.back().back() != start) {
            parts.push_back({start});
        }
        parts.back().push_back(end);
        connected = exit == 1;
    }
    return parts;
}
