#pragma once

#include "RectCoord.h"
#include "Vec2D.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

// Split at geographic tile edges before projecting to the globe. Keep the
// buffered stations for tangents, caps and distances, but mark which segments
// may draw. A ground-projected stencil would clip the top of a raised ribbon.
inline std::vector<bool> splitVerticalLineAtTileEdges(std::vector<Vec2D> &line, const RectCoord &bounds) {
    if (line.size() < 2) return {};

    struct Cut {
        double t;
        int axis;
        double edge;
    };
    const auto owns = [](double value, double first, double last) {
        return first < last ? value >= first && value < last : value <= first && value > last;
    };
    std::vector<Vec2D> split;
    std::vector<bool> ownedSegments;
    split.reserve(line.size());
    ownedSegments.reserve(line.size() - 1);
    split.push_back(line.front());
    for (size_t i = 1; i < line.size(); ++i) {
        const auto &a = line[i - 1];
        const auto &b = line[i];
        std::array<Cut, 4> cuts;
        size_t count = 0;
        const auto cutAt = [&](double start, double end, double edge, int axis) {
            if (std::min(start, end) < edge && edge < std::max(start, end)) {
                cuts[count++] = {(edge - start) / (end - start), axis, edge};
            }
        };
        cutAt(a.x, b.x, bounds.topLeft.x, 0);
        cutAt(a.x, b.x, bounds.bottomRight.x, 0);
        cutAt(a.y, b.y, bounds.topLeft.y, 1);
        cutAt(a.y, b.y, bounds.bottomRight.y, 1);
        std::sort(cuts.begin(), cuts.begin() + count, [](const Cut &a, const Cut &b) { return a.t < b.t; });
        const auto append = [&](const Vec2D &point) {
            if (point == split.back()) return;
            ownedSegments.push_back(
                owns(std::lerp(split.back().x, point.x, 0.5), bounds.topLeft.x, bounds.bottomRight.x) &&
                owns(std::lerp(split.back().y, point.y, 0.5), bounds.topLeft.y, bounds.bottomRight.y));
            split.push_back(point);
        };
        for (size_t j = 0; j < count;) {
            const double t = cuts[j].t;
            Vec2D point(std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t));
            do {
                if (cuts[j].axis == 0) point.x = cuts[j].edge;
                else point.y = cuts[j].edge;
                ++j;
            } while (j < count && cuts[j].t == t);
            append(point);
        }
        append(b);
    }
    line = std::move(split);
    return ownedSegments;
}
