/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "SymbolLineGeometryCache.h"
#include "CoordinateSystemIdentifiers.h"
#include "Matrix.h"
#include "TrigonometryLUT.h"
#include <algorithm>
#include <cmath>

std::shared_ptr<SymbolLineGeometryCache> SymbolLineGeometryCache::create(const std::shared_ptr<CoordinateConversionHelperInterface> &converter,
                                                                         const std::vector<Vec2D> &lineCoordinates,
                                                                         int32_t systemIdentifier,
                                                                         bool is3d) {
    if (lineCoordinates.size() < 2) {
        return nullptr;
    }

    auto cache = std::shared_ptr<SymbolLineGeometryCache>(new SymbolLineGeometryCache());
    cache->is3d = is3d;
    cache->tileLineCoordinates = lineCoordinates;
    cache->renderLineCoordinates.reserve(lineCoordinates.size());
    for (const auto &coordinate : lineCoordinates) {
        cache->renderLineCoordinates.push_back(
            Vec3DHelper::toVec(converter->convertToRenderSystem(Vec2DHelper::toCoord(coordinate, systemIdentifier))));
    }

    if (is3d) {
        cache->buildCartesianVertices();
    }

    cache->screenLineCoordinates.reserve(cache->renderLineCoordinates.size());
    for (const auto &coordinate : cache->renderLineCoordinates) {
        cache->screenLineCoordinates.emplace_back(coordinate.x, coordinate.y);
    }

    if (!is3d) {
        cache->screenSegmentLengths.resize(cache->screenLineCoordinates.size() - 1, 0.0);
        for (size_t i = 0; i + 1 < cache->screenLineCoordinates.size(); ++i) {
            cache->screenSegmentLengths[i] =
                Vec2DHelper::distance(cache->screenLineCoordinates[i], cache->screenLineCoordinates[i + 1]);
        }
    }

    return cache;
}

void SymbolLineGeometryCache::buildCartesianVertices() {
    cartesianRenderLineCoordinates.clear();
    cartesianRenderLineCoordinates.reserve(renderLineCoordinates.size());

    std::vector<double> elevations(renderLineCoordinates.size(), 0.0);
    if (terrainElevationReader) {
        std::vector<Coord> coordinates;
        coordinates.reserve(renderLineCoordinates.size());
        for (const auto &point : renderLineCoordinates) {
            coordinates.emplace_back(CoordinateSystemIdentifiers::UnitSphere(), point.x, point.y, 1.0);
        }
        elevations = terrainElevationReader->sample(coordinates);
    }
    terrainKnown.resize(renderLineCoordinates.size());
    for (size_t i = 0; i < renderLineCoordinates.size(); ++i) {
        const auto &coordinate = renderLineCoordinates[i];
        double sinX, cosX, sinY, cosY;
        lut::sincos(coordinate.y, sinY, cosY);
        lut::sincos(coordinate.x, sinX, cosX);

        terrainKnown[i] = std::isfinite(elevations[i]);
        // Unknown vertices remain finite for indexing, but labels traversing their
        // segments are rejected before glyphs or collision bounds are emitted.
        const double r = coordinate.z + (terrainKnown[i] ? elevations[i] / 6378137.0 : 0.0);

        cartesianRenderLineCoordinates.emplace_back(r * sinY * cosX, r * cosY, -r * sinY * sinX);
    }
}

void SymbolLineGeometryCache::setTerrainElevationReader(const std::shared_ptr<TerrainElevationReader> &reader) {
    if (terrainElevationReader == reader) return;
    terrainElevationReader = reader;
    if (is3d) buildCartesianVertices();
    screenProjectionValid = false;
}

bool SymbolLineGeometryCache::hasTerrainElevation(int fromIndex, int toIndex, bool reversed) const {
    if (!is3d || !terrainElevationReader) return true;
    const int first = std::max(0, std::min(fromIndex, toIndex));
    const int last = std::min(static_cast<int>(terrainKnown.size()) - 1, std::max(fromIndex, toIndex) + 1);
    for (int i = first; i <= last; ++i) {
        if (!terrainKnown[mapArrayIndex(i, reversed)]) return false;
    }
    return true;
}

void SymbolLineGeometryCache::ensureScreenProjection3D(const std::vector<float> &vpMatrix, const Vec3D &origin, const Vec2I &viewportSize) {
    if (!is3d || renderLineCoordinates.empty()) {
        return;
    }

    if (screenProjectionValid &&
        lastViewportSize.x == viewportSize.x &&
        lastViewportSize.y == viewportSize.y &&
        lastProjectionOrigin == origin &&
        lastVpMatrix == vpMatrix) {
        return;
    }

    lastViewportSize = viewportSize;
    lastProjectionOrigin = origin;
    lastVpMatrix = vpMatrix;
    screenProjectionValid = true;

    for (size_t i = 0; i < cartesianRenderLineCoordinates.size(); ++i) {
        const auto &cartesian = cartesianRenderLineCoordinates[i];
        const auto &projected = Matrix::multiply(vpMatrix, Vec4D(cartesian.x - origin.x, cartesian.y - origin.y, cartesian.z - origin.z, 1.0));

        screenLineCoordinates[i].x = projected.x * viewportSize.x / 2.0 + viewportSize.x / 2.0;
        screenLineCoordinates[i].y = viewportSize.y / 2.0 - projected.y * viewportSize.y / 2.0;
    }
}

size_t SymbolLineGeometryCache::mapArrayIndex(size_t arrayIndex, bool reversed) const {
    if (!reversed || renderLineCoordinates.empty()) {
        return arrayIndex;
    }
    return renderLineCoordinates.size() - 1 - arrayIndex;
}

double SymbolLineGeometryCache::screenSegmentLengthAt(int segmentIndex, bool reversed) const {
    const auto segmentCount = screenSegmentLengths.size();
    const auto segmentIndexInStorage = reversed
        ? segmentCount - 1 - (size_t)segmentIndex
        : (size_t)segmentIndex;
    return screenSegmentLengths[segmentIndexInStorage];
}

Vec2D SymbolLineGeometryCache::pointOnSegment(const std::vector<Vec3D> &coordinates, int segmentIndex, double percentage, bool reversed) const {
    const size_t count = coordinates.size();
    const int nextIndex = segmentIndex + 1 < (int)count ? segmentIndex + 1 : segmentIndex;
    const auto &start = coordinates[mapArrayIndex((size_t)segmentIndex, reversed)];
    const auto &end = coordinates[mapArrayIndex((size_t)nextIndex, reversed)];
    return Vec2D(start.x + (end.x - start.x) * percentage,
                 start.y + (end.y - start.y) * percentage);
}

Vec2D SymbolLineGeometryCache::pointOnScreenSegment(int segmentIndex, double percentage, bool reversed) const {
    const size_t count = screenLineCoordinates.size();
    const int nextIndex = segmentIndex + 1 < (int)count ? segmentIndex + 1 : segmentIndex;
    const auto &start = screenLineCoordinates[mapArrayIndex((size_t)segmentIndex, reversed)];
    const auto &end = screenLineCoordinates[mapArrayIndex((size_t)nextIndex, reversed)];
    return Vec2D(start.x + (end.x - start.x) * percentage,
                 start.y + (end.y - start.y) * percentage);
}

Vec2D SymbolLineGeometryCache::pointOnTileSegment(int segmentIndex, double percentage, bool reversed) const {
    const size_t count = tileLineCoordinates.size();
    const int nextIndex = segmentIndex + 1 < (int)count ? segmentIndex + 1 : segmentIndex;
    const auto &start = tileLineCoordinates[mapArrayIndex((size_t)segmentIndex, reversed)];
    const auto &end = tileLineCoordinates[mapArrayIndex((size_t)nextIndex, reversed)];
    return Vec2D(start.x + (end.x - start.x) * percentage,
                 start.y + (end.y - start.y) * percentage);
}

Vec2D SymbolLineGeometryCache::renderPointAt(int segmentIndex, double percentage, bool reversed) const {
    return pointOnSegment(renderLineCoordinates, segmentIndex, percentage, reversed);
}

Vec2D SymbolLineGeometryCache::screenPointAt(int segmentIndex, double percentage, bool reversed) const {
    return pointOnScreenSegment(segmentIndex, percentage, reversed);
}

Vec2D SymbolLineGeometryCache::tilePointAt(int segmentIndex, double percentage, bool reversed) const {
    return pointOnTileSegment(segmentIndex, percentage, reversed);
}

LineSegmentIndex SymbolLineGeometryCache::findReferencePoint(const Vec3D &point, bool reversed) const {
    if (screenLineCoordinates.size() < 2) {
        return LineSegmentIndex(0, 0.0);
    }

    auto distance = std::numeric_limits<double>::max();
    const auto point2D = Vec2D(point.x, point.y);

    double tMin = 0.0;
    int iMin = 0;

    const size_t count = screenLineCoordinates.size();
    Vec2D start = screenLineCoordinates[mapArrayIndex(0, reversed)];
    for (size_t i = 1; i < count; ++i) {
        const auto &end = screenLineCoordinates[mapArrayIndex(i, reversed)];

        const auto lengthSquared = Vec2DHelper::distanceSquared(start, end);

        double t = 0.0;
        double dist = 0.0;

        if (lengthSquared > 0) {
            const auto endMinusStart = Vec2D(end.x - start.x, end.y - start.y);
            t = Vec2D(point.x - start.x, point.y - start.y) * endMinusStart / lengthSquared;

            if (t > 1.0) {
                start = end;
                continue;
            }

            const auto proj = Vec2D(start.x + t * endMinusStart.x, start.y + t * endMinusStart.y);
            dist = Vec2DHelper::distanceSquared(proj, point2D);
        } else {
            dist = Vec2DHelper::distanceSquared(start, point2D);
        }

        if (dist < distance) {
            tMin = t;
            iMin = (int)i - 1;
            distance = dist;
        }

        start = end;
    }

    if (distance == std::numeric_limits<double>::max() && count >= 2) {
        // All segments had t > 1 — the reference point is past the line end; clamp to last segment
        return LineSegmentIndex((int)count - 2, 1.0);
    }

    return LineSegmentIndex(iMin, tMin);
}

void SymbolLineGeometryCache::indexAtDistance(const LineSegmentIndex &index, const Vec2D &currentPoint, double distance, bool reversed, LineSegmentIndex &result) const {
    const size_t vertexCount = renderLineCoordinates.size();
    auto dist = std::abs(distance);

    int currentI = index.index;
    double currentPercentage = index.percentage;
    Vec2D current = currentPoint;

    if (distance >= 0) {
        const auto start = std::min(index.index + 1, (int)vertexCount - 1);

        for (int i = start; i < (int)vertexCount; i++) {
            double d;
            if (is3d) {
                const auto &next = screenLineCoordinates[mapArrayIndex((size_t)i, reversed)];
                d = Vec2DHelper::distance(current, next);
                if (dist > d) {
                    current.x = next.x;
                    current.y = next.y;
                }
            } else {
                if (index.index == (int)vertexCount - 1) {
                    d = 0.0;
                } else if (i == start) {
                    d = screenSegmentLengthAt(index.index, reversed) * (1.0 - index.percentage);
                } else {
                    d = screenSegmentLengthAt(i - 1, reversed);
                }
            }

            if (dist > d) {
                dist -= d;
                currentI = i;
                currentPercentage = 0;
            } else {
                result.index = currentI;
                result.percentage = currentPercentage + dist / d * (1.0 - currentPercentage);
                return;
            }
        }
    } else {
        const auto start = index.index;

        for (int i = start; i >= 0; i--) {
            double d;
            if (is3d) {
                const auto &next = screenLineCoordinates[mapArrayIndex((size_t)i, reversed)];
                d = Vec2DHelper::distance(current, next);
                if (dist > d) {
                    current.x = next.x;
                    current.y = next.y;
                }
            } else {
                if (index.index == (int)vertexCount - 1) {
                    d = 0.0;
                } else if (i == start) {
                    d = screenSegmentLengthAt(index.index, reversed) * index.percentage;
                } else {
                    d = screenSegmentLengthAt(i, reversed);
                }
            }

            if (dist > d) {
                dist -= d;
                currentI = i;
                currentPercentage = 0.0;
            } else {
                if (i == currentI) {
                    result.index = i;
                    result.percentage = currentPercentage - currentPercentage * dist / d;
                    return;
                } else {
                    result.index = i;
                    result.percentage = 1.0 - dist / d;
                    return;
                }
            }
        }
    }

    result = LineSegmentIndex(currentI, currentPercentage);
}
