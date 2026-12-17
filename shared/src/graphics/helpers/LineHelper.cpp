/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <stdexcept>
#include "LineHelper.h"
#include "Tiled2dMapElevationProvider.h"
#include "Vec2DHelper.h"
#include "Vec2FHelper.h"

#include <cmath>
#include <utility>
#include <optional>

std::vector<Coord> LineHelper::drapePolyline(
    const std::vector<Coord> &coordinates, const std::vector<ElevationTileReference> &elevationTiles,
    const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper, bool applyElevation) {
    struct Tile {
        RectD bounds;
        std::shared_ptr<CpuElevationGrid> grid;
    };
    std::vector<Tile> tiles;
    for (const auto &reference : elevationTiles) {
        const auto &grid = reference.cpuGrid;
        if (!grid || !grid->valid()) continue;
        const auto bounds = conversionHelper->convertRectToRenderSystem(reference.tileBounds);
        const RectD rect(bounds.topLeft.x, bounds.topLeft.y, bounds.bottomRight.x - bounds.topLeft.x,
                         bounds.bottomRight.y - bounds.topLeft.y);
        if (rect.width != 0.0 && rect.height != 0.0) tiles.push_back({rect, grid});
    }

    std::vector<Coord> result;
    auto append = [&](Coord coordinate) {
        for (const auto &tile : tiles) {
            if (!applyElevation) break;
            const auto &b = tile.bounds;
            const double x = coordinate.x - std::round((coordinate.x - b.x - b.width * 0.5) / (2.0 * M_PI)) * (2.0 * M_PI);
            const double u = (x - b.x) / b.width, v = (coordinate.y - b.y) / b.height;
            if (u < -1e-9 || u > 1.0 + 1e-9 || v < -1e-9 || v > 1.0 + 1e-9) continue;
            coordinate.z += tile.grid->sample(u, v);
            break; // Snapshot order preserves provider and resolution priority.
        }
        result.push_back(coordinate);
    };

    std::optional<Coord> previous;
    for (const auto &coordinate : coordinates) {
        auto end = conversionHelper->convertToRenderSystem(coordinate);
        if (!std::isfinite(end.x) || !std::isfinite(end.y) || !std::isfinite(end.z)) return {};
        if (!previous) {
            append(end);
            previous = end;
            continue;
        }
        const auto start = *previous;
        end.x = start.x + std::remainder(end.x - start.x, 2.0 * M_PI);
        const double dx = end.x - start.x, dy = end.y - start.y;
        std::vector<double> fractions{1.0};
        for (const auto &tile : tiles) {
            auto b = tile.bounds;
            b.x += std::round((start.x + dx * 0.5 - b.x - b.width * 0.5) / (2.0 * M_PI)) * (2.0 * M_PI);
            double first = 0.0, last = 1.0;
            auto clip = [&](double value, double delta, double low, double high) {
                if (low > high) std::swap(low, high);
                if (delta == 0.0) return value >= low && value <= high;
                double a = (low - value) / delta, z = (high - value) / delta;
                if (a > z) std::swap(a, z);
                first = std::max(first, a);
                last = std::min(last, z);
                return first <= last;
            };
            if (!clip(start.x, dx, b.x, b.x + b.width) || !clip(start.y, dy, b.y, b.y + b.height)) continue;
            const double texels = std::max(std::abs(dx / b.width) * tile.grid->width,
                                           std::abs(dy / b.height) * tile.grid->height) * (last - first);
            const int steps = static_cast<int>(std::clamp(std::ceil(texels), 1.0, 8192.0));
            for (int i = 0; i <= steps; ++i) {
                const double t = first + (last - first) * i / steps;
                if (t > 0.0) fractions.push_back(t);
            }
        }
        std::sort(fractions.begin(), fractions.end());
        fractions.erase(std::unique(fractions.begin(), fractions.end()), fractions.end());
        for (double t : fractions) {
            append(Coord(start.systemIdentifier, start.x + dx * t, start.y + dy * t, start.z + (end.z - start.z) * t));
        }
        previous = end;
    }
    return result;
}

bool LineHelper::pointWithin(const std::shared_ptr<LineInfoInterface> &line,
                        const Coord &point,
                        double pointSystemDistance,
                        const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper) {
    return LineHelper::pointWithin(line->getCoordinates(), point, pointSystemDistance, conversionHelper);
}

bool LineHelper::pointWithin(const std::vector<::Coord> &coordinates,
                        const Coord &point,
                        double pointSystemDistance,
                        const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper) {

    auto pointInRenderSystem = conversionHelper->convertToRenderSystem(point);
    auto distanceThresholdSquared = pointSystemDistance * pointSystemDistance;

    std::optional<Coord> lastPoint = std::nullopt;
    for (auto const &coord: coordinates) {
        auto linePointInRenderSystem = conversionHelper->convertToRenderSystem(coord);

        if (lastPoint.has_value()) {
            auto distance = LineHelper::distanceSquared(pointInRenderSystem, *lastPoint, linePointInRenderSystem).first;
            if (distance < distanceThresholdSquared) {
                return true;
            }
        }

        lastPoint = linePointInRenderSystem;
    }
    return false;
}

bool LineHelper::pointWithin(const std::vector<::Vec2D> &coordinates,
                        const Coord &point,
                        const int32_t systemIdentifier,
                        double pointSystemDistance,
                        const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper) {

    auto pointInRenderSystem = conversionHelper->convertToRenderSystem(point);
    auto distanceThresholdSquared = pointSystemDistance * pointSystemDistance;

    std::optional<Coord> lastPoint = std::nullopt;
    for (auto const &coord: coordinates) {
        auto linePointInRenderSystem = conversionHelper->convertToRenderSystem(Coord(systemIdentifier, coord.x, coord.y, 0.0));

        if (lastPoint.has_value()) {
            auto distance = LineHelper::distanceSquared(pointInRenderSystem, *lastPoint, linePointInRenderSystem).first;
            if (distance < distanceThresholdSquared) {
                return true;
            }
        }

        lastPoint = linePointInRenderSystem;
    }
    return false;
}

std::vector<Vec2D> LineHelper::subdividePolyline(const std::vector<Vec2D>& polyline, double maxSegmentLength,
                                                const std::vector<double>* progress,
                                                std::vector<double>* subdividedProgress) {
    std::vector<Vec2D> newPolyline;
    if (polyline.empty()) return newPolyline;
    const bool hasProgress = progress && subdividedProgress;
    if (hasProgress) {
        if (progress->size() != polyline.size()) throw std::invalid_argument("Line progress must match coordinates");
        subdividedProgress->clear();
        subdividedProgress->push_back(progress->front());
    }
    newPolyline.push_back(polyline[0]);

    for (size_t i = 1; i < polyline.size(); ++i) {
        const Vec2D start = newPolyline.back();
        const Vec2D& end = polyline[i];

        double segmentLength = Vec2DHelper::distance(start, end);

        if (segmentLength > maxSegmentLength) {
            // Calculate number of divisions needed
            int numDivisions = static_cast<int>(std::ceil(segmentLength / maxSegmentLength));

            for (int j = 1; j <= numDivisions; ++j) {
                double t = static_cast<double>(j) / numDivisions;
                newPolyline.push_back(Vec2DHelper::interpolate(start, end, t));
                if (hasProgress) subdividedProgress->push_back((*progress)[i-1] + ((*progress)[i] - (*progress)[i-1]) * t);
            }
        } else {
            newPolyline.push_back(end);
            if (hasProgress) subdividedProgress->push_back((*progress)[i]);
        }
    }

    return newPolyline;
}

template<typename TF, typename TVec, typename TVecHelper>
static std::pair<TF, TF> distanceSquared(const TVec &pt, const TVec &p1, const TVec &p2) {

    const TVec l = p2 - p1;

    if ((std::abs(l.x) <= std::numeric_limits<TF>::epsilon()) &&
        (std::abs(l.y) <= std::numeric_limits<TF>::epsilon()))
    {
        // It's a point not a line segment.
        return std::make_pair(TVecHelper::distanceSquared(pt, p1), TF(0.0));
    }

    // Calculate the t that minimizes the distance.
    const TF t = ((pt - p1) * l) / (l * l);

    // See if this represents one of the segment's
    // end points or a point in the middle.
    if (t <= TF(0.0)) {
        return std::make_pair(TVecHelper::distanceSquared(pt, p1), TF(0.0));
    }
    else if (t >= TF(1.0)) {
        return std::make_pair(TVecHelper::distanceSquared(pt, p2), TF(1.0));
    }
    else {
        const TVec ptProjected = p1 + (l * t);
        return std::make_pair(TVecHelper::distanceSquared(pt, ptProjected), t);
    }
}

std::pair<float, float> LineHelper::distanceSquared(const Vec2F &pt, const Vec2F &p1, const Vec2F &p2) {
  return ::distanceSquared<float, Vec2F, Vec2FHelper>(pt, p1, p2);
}

std::pair<double, double> LineHelper::distanceSquared(const Vec2D &pt, const Vec2D &p1, const Vec2D &p2) {
  return ::distanceSquared<double, Vec2D, Vec2DHelper>(pt, p1, p2);
}

std::pair<double, double> LineHelper::distanceSquared(const Coord &pt, const Coord &p1, const Coord &p2) {
    return distanceSquared(Vec2D(pt.x, pt.y), Vec2D(p1.x, p1.y), Vec2D(p2.x, p2.y));
}
