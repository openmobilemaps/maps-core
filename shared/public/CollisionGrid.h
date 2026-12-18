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

#include "Matrix.h"
#include "RectD.h"
#include "Vec2I.h"
#include "Vec3D.h"
#include "CircleD.h"
#include "CollisionPrimitives.h"
#include "CollisionUtil.h"
#include "LogarithmicDepthSettings.h"
#include <unordered_map>
#include <utility>
#include <vector>

struct IndexRange {
public:
    int16_t xMin = std::numeric_limits<int16_t>::max();
    int16_t xMax = std::numeric_limits<int16_t>::min();
    int16_t yMin = std::numeric_limits<int16_t>::max();
    int16_t yMax = std::numeric_limits<int16_t>::min();

    void addXIndex(int16_t index, int16_t maxX) {
        if (index < xMin) {
            xMin = std::max(index, int16_t(0));
        }
        if (index > xMax) {
            xMax = std::min(index, maxX);
        }
    }

    void addYIndex(int16_t index, int16_t maxY) {
        if (index < yMin) {
            yMin = std::max(index, int16_t(0));
        }
        if (index > yMax) {
            yMax = std::min(index, maxY);
        }
    }

    bool isValid(int16_t maxX, int16_t maxY) const {
        return xMin <= maxX && xMax >= 0 && yMin <= maxY && yMax >= 0;
    }
};

class CollisionGrid {
public:
    CollisionGrid(const std::vector<double> &vpMatrix, const Vec2I &size, float gridAngle, bool alwaysInsert, bool is3d, const Vec3D &origin,
                  const Vec3D &cameraPosition = Vec3D(0.0, 0.0, 0.0),
                  const float *depthBuffer = nullptr, const Vec2I &depthBufferSize = Vec2I(0, 0),
                  const LogarithmicDepthSettings &logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0))
            : origin(origin), cameraPosition(cameraPosition), logarithmicDepthSettings(logarithmicDepthSettings) {
        reset(vpMatrix, size, gridAngle, alwaysInsert, is3d, origin, cameraPosition, depthBuffer, depthBufferSize, logarithmicDepthSettings);
    }

    void reset(const std::vector<double> &vpMatrix, const Vec2I &size, float gridAngle, bool alwaysInsert, bool is3d,
               const Vec3D &origin, const Vec3D &cameraPosition = Vec3D(0.0, 0.0, 0.0),
               const float *depthBuffer = nullptr, const Vec2I &depthBufferSize = Vec2I(0, 0),
               const LogarithmicDepthSettings &logarithmicDepthSettings = LogarithmicDepthSettings(false, 1.0, 2.0)) {
        clear();
        this->vpMatrix = vpMatrix;
        sinNegGridAngle = std::sin(-gridAngle * M_PI / 180.0);
        cosNegGridAngle = std::cos(-gridAngle * M_PI / 180.0);
        this->alwaysInsert = alwaysInsert;
        this->is3d = is3d;
        this->origin = origin;
        this->cameraPosition = cameraPosition;
        this->depthBuffer = depthBuffer;
        this->depthBufferSize = depthBufferSize;
        this->logarithmicDepthSettings = logarithmicDepthSettings;
        cellSize = std::min(size.x, size.y) / (float) numCellsMinDim;
        inverseCellSize = cellSize > 0 ? 1.0 / cellSize : 0.0;
        const double screenExtentStep = std::min(size.x, size.y) / 20.0f;
        minScreen = -4 * screenExtentStep;
        maxScreenX = (screenExtentStep > 0 ? std::ceil(size.x / screenExtentStep) + 4 : 0) * screenExtentStep;
        maxScreenY = (screenExtentStep > 0 ? std::ceil(size.y / screenExtentStep) + 4 : 0) * screenExtentStep;
        numCellsX = (cellSize > 0 ? std::ceil(maxScreenX / cellSize) : 0.0) + numCellsPadding;
        numCellsY = (cellSize > 0 ? std::ceil(maxScreenY / cellSize) : 0.0) + numCellsPadding;
        halfWidth = size.x / 2.0f;
        halfHeight = size.y / 2.0f;
        const size_t cellCount = size_t(numCellsX) * numCellsY;
        gridCircles.resize(cellCount);
        if (!gridRects.empty()) gridRects.resize(cellCount);
    }

    // End a pass, retaining vector capacity for reuse. Call reset() before the next pass.
    void clear() {
        for (auto &cell : gridCircles) {
            cell.clear();
        }
        for (auto &cell : gridRects) {
            cell.clear();
        }
        projectedCircleBuffer.clear();
        circleSubmissionBuffer.clear();
        // Spacing keys can change without bound as tiles change; release their nodes and buckets.
        decltype(spacedRects){}.swap(spacedRects);
        decltype(spacedCircles){}.swap(spacedCircles);
        depthBuffer = nullptr;
        depthBufferSize = Vec2I(0, 0);
    }

    /**
     * Add a collision grid aligned rectangle (when projected with the provided vpMatrix) and receive the feedback,
     * if it has collided with the previous content of the grid. Only added, when not colliding!
     * return true (1) if collision, or true (2) if outside of bounds
     */
    uint8_t addAndCheckCollisionAlignedRect(const CollisionRectD &rectangle) {
        CollisionUtil::CollisionEnvironment env(vpMatrix, is3d, temp1, temp2, halfWidth, halfHeight, sinNegGridAngle, cosNegGridAngle, origin, cameraPosition, depthBuffer, depthBufferSize.x, depthBufferSize.y, logarithmicDepthSettings);
        Vec2D projectedAnchor(0, 0);
        const auto &projectedRectangle = CollisionUtil::getProjectedRectangle(
            rectangle, env, rectangle.contentHash != 0 && rectangle.symbolSpacing > 0 ? &projectedAnchor : nullptr);
        if (!projectedRectangle) {
            // An unprojectable 3D anchor (terrain, globe horizon or behind the camera)
            // must hide the symbol. Only a projected rectangle fully outside the grid
            // retains its previous placement below.
            return (env.anchorOccluded || is3d) ? 1 : 2;
        }
        const IndexRange &indexRange = getIndexRangeForRectangle(*projectedRectangle);
        if (!indexRange.isValid(numCellsX - 1, numCellsY - 1)) {
            return 2; // Fully outside of bounds - not relevant
        }

        if (gridRects.empty()) {
            const size_t cellCount = size_t(numCellsX) * numCellsY;
            gridRects.resize(cellCount);
        }

        if (rectangle.contentHash != 0 && rectangle.symbolSpacing > 0) {
            const double spacingSquared = rectangle.symbolSpacing * rectangle.symbolSpacing;
            const auto &equalRects = spacedRects.find(rectangle.contentHash);
            if (equalRects != spacedRects.end()) {
                for (const auto &other : equalRects->second) {
                    const double dx = projectedAnchor.x - other.second.x;
                    const double dy = projectedAnchor.y - other.second.y;
                    // Accept exact spacing despite floating-point projection rounding.
                    if (dx * dx + dy * dy < spacingSquared * (1.0 - 1e-12)) {
                        return 1;
                    }
                }
            }
            const auto &equalCircles = spacedCircles.find(rectangle.contentHash);
            if (equalCircles != spacedCircles.end()) {
                for (const auto &other : equalCircles->second) {
                    // Assume equal symbol spacing for all primitives with matching content
                    if (CollisionUtil::checkRectCircleCollision(*projectedRectangle, other, rectangle.symbolSpacing)) {
                        return 1;
                    }
                }
            }
        }

        if (alwaysInsert) {
            return checkRectInsertAlways(rectangle, *projectedRectangle, projectedAnchor, indexRange);
        } else {
            return checkRectInsertOnCollision(rectangle, *projectedRectangle, projectedAnchor, indexRange);
        }
    }

    // Check the world-space anchor independently of collision geometry. Overlapping
    // components may submit no primitives, and map-aligned circles are already projected.
    bool isAnchorVisible3d(double sphericalX, double sphericalY, double elevation) {
        if (!is3d) return true;
        CollisionUtil::CollisionEnvironment env(vpMatrix, true, temp1, temp2, halfWidth, halfHeight,
                                                sinNegGridAngle, cosNegGridAngle, origin, cameraPosition,
                                                depthBuffer, depthBufferSize.x, depthBufferSize.y, logarithmicDepthSettings);
        return CollisionUtil::getProjectedRectangle(
            CollisionRectD(sphericalX, sphericalY, 0.0, 0.0, 0.0, 0.0, 0, 0.0, elevation), env).has_value();
    }

    /**
    * Add a vector of circles (which are then projected with the provided vpMatrix) and receive the feedback, if they have collided
    * with the previous content of the grid. Assumed to remain circles in the projected space. Only added, when not colliding!
    */
    uint8_t addAndCheckCollisionCircles(const std::vector<CollisionCircleD> &circles) {
        if (circles.empty()) {
            // No circles -> no colliding
            return 0;
        }

        projectedCircleBuffer.clear();
        projectedCircleBuffer.reserve(circles.size());
        CollisionUtil::CollisionEnvironment env(vpMatrix, is3d, temp1, temp2, halfWidth, halfHeight,
                                                sinNegGridAngle, cosNegGridAngle, origin, cameraPosition);
        for (const auto &circle: circles) {
            auto projectedCircle = CollisionUtil::getProjectedCircle(circle, env);
            if (!projectedCircle) {
                return 2; // Fully outside of bounds - not relevant
            }
            IndexRange indexRange = getIndexRangeForCircle(*projectedCircle);
            if (indexRange.isValid(numCellsX - 1, numCellsY - 1)) {
                projectedCircleBuffer.emplace_back(*projectedCircle, indexRange, circle.contentHash, circle.symbolSpacing);
            }
        }

        if (projectedCircleBuffer.empty()) {
            // no valid IndexRanges
            return 2;
        }

        for (const auto &[projectedCircle, indexRange, contentHash, symbolSpacing]: projectedCircleBuffer) {

            if (contentHash != 0 && symbolSpacing > 0) {
                const auto &equalRects = spacedRects.find(contentHash);
                if (equalRects != spacedRects.end()) {
                    for (const auto &other: equalRects->second) {
                        // Assume equal symbol spacing for all primitives with matching content
                        if (CollisionUtil::checkRectCircleCollision(other.first, projectedCircle, symbolSpacing)) {
                            return 1;

                        }
                    }
                }
                const auto &equalCircles = spacedCircles.find(contentHash);
                if (equalCircles != spacedCircles.end()) {
                    for (const auto &other: equalCircles->second) {
                        // Assume equal symbol spacing for all primitives with matching content
                        if (CollisionUtil::checkCircleCollision(projectedCircle, other, symbolSpacing)) {
                            return 1;
                        }
                    }
                }
            }
        }

        if (alwaysInsert) {
            return checkCirclesInsertAlways(projectedCircleBuffer);
        } else {
            return checkCirclesInsertOnCollision(projectedCircleBuffer);
        }
    }

private:
    uint8_t checkRectInsertOnCollision(const CollisionRectD &rectangle, const RectD &projectedRectangle,
                                     const Vec2D &projectedAnchor, const IndexRange &indexRange) {
        for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
            for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                for (const auto &rect: gridRects[y * numCellsX + x]) {
                    if (CollisionUtil::checkRectCollision(projectedRectangle, rect)) {
                        return 1;
                    }
                }
                for (const auto &circle: gridCircles[y * numCellsX + x]) {
                    if (CollisionUtil::checkRectCircleCollision(projectedRectangle, circle)) {
                        return 1;
                    }
                }
            }
        }

        for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
            for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                gridRects[y * numCellsX + x].emplace_back(projectedRectangle);
            }
        }
        if (rectangle.contentHash != 0 && rectangle.symbolSpacing > 0) {
            spacedRects[rectangle.contentHash].emplace_back(projectedRectangle, projectedAnchor);
        }

        return 0;
    }

    uint8_t checkRectInsertAlways(const CollisionRectD &rectangle, const RectD &projectedRectangle,
                                 const Vec2D &projectedAnchor, const IndexRange &indexRange) {
        bool colliding = false;
        for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
            for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                if (!colliding) {
                    for (const auto &rect: gridRects[y * numCellsX + x]) {
                        if (CollisionUtil::checkRectCollision(projectedRectangle, rect)) {
                            colliding = true;
                        }
                    }
                    for (const auto &circle: gridCircles[y * numCellsX + x]) {
                        if (CollisionUtil::checkRectCircleCollision(projectedRectangle, circle)) {
                            colliding = true;
                        }
                    }
                }
                gridRects[y * numCellsX + x].emplace_back(projectedRectangle);
            }
        }

        if (rectangle.contentHash != 0 && rectangle.symbolSpacing > 0) {
            spacedRects[rectangle.contentHash].emplace_back(projectedRectangle, projectedAnchor);
        }

        return colliding ? 1 : 0;
    }

    uint8_t checkCirclesInsertOnCollision(const std::vector<std::tuple<CircleD, IndexRange, size_t, int16_t>> &projectedCircles) {
        if (projectedCircles.size() == 1) {
            const auto &[circle, range, hash, spacing] = projectedCircles.front();
            const RectD bounds(circle.x - circle.radius, circle.y - circle.radius, 2 * circle.radius, 2 * circle.radius);
            for (int16_t y = range.yMin; y <= range.yMax; ++y) {
                for (int16_t x = range.xMin; x <= range.xMax; ++x) {
                    if (!gridRects.empty()) {
                        for (const auto &rect : gridRects[y * numCellsX + x]) {
                            if (!CollisionUtil::checkRectCollision(bounds, rect)) continue;
                            if (CollisionUtil::checkRectCircleCollision(rect, circle)) return 1;
                        }
                    }
                    for (const auto &other : gridCircles[y * numCellsX + x]) {
                        if (CollisionUtil::checkCircleCollision(circle, other)) return 1;
                    }
                }
            }
            for (int16_t y = range.yMin; y <= range.yMax; ++y) {
                for (int16_t x = range.xMin; x <= range.xMax; ++x) {
                    gridCircles[y * numCellsX + x].push_back(circle);
                }
            }
            if (hash != 0 && spacing > 0) spacedCircles[hash].push_back(circle);
            return 0;
        }
        const auto &firstRange = std::get<1>(projectedCircles.front());
        const bool shareCells = std::all_of(projectedCircles.begin() + 1, projectedCircles.end(), [&](const auto &circle) {
            const auto &range = std::get<1>(circle);
            return range.xMin == firstRange.xMin && range.xMax == firstRange.xMax &&
                   range.yMin == firstRange.yMin && range.yMax == firstRange.yMax;
        });
        bool hasCandidates = false;
        if (shareCells) {
            for (int16_t y = firstRange.yMin; y <= firstRange.yMax && !hasCandidates; y++) {
                for (int16_t x = firstRange.xMin; x <= firstRange.xMax; x++) {
                    if ((!gridRects.empty() && !gridRects[y * numCellsX + x].empty()) || !gridCircles[y * numCellsX + x].empty()) {
                        hasCandidates = true;
                        break;
                    }
                }
            }
        }
        if (shareCells && hasCandidates) {
            const auto &first = std::get<0>(projectedCircles.front());
            double minX = first.x - first.radius, maxX = first.x + first.radius;
            double minY = first.y - first.radius, maxY = first.y + first.radius;
            for (const auto &[circle, indexRange, contentHash, symbolSpacing] : projectedCircles) {
                minX = std::min(minX, circle.x - circle.radius);
                maxX = std::max(maxX, circle.x + circle.radius);
                minY = std::min(minY, circle.y - circle.radius);
                maxY = std::max(maxY, circle.y + circle.radius);
            }
            // The bounds only reject distant candidates; collisions still use every glyph circle.
            const RectD bounds(minX, minY, maxX - minX, maxY - minY);
            for (int16_t y = firstRange.yMin; y <= firstRange.yMax; y++) {
                for (int16_t x = firstRange.xMin; x <= firstRange.xMax; x++) {
                    if (!gridRects.empty()) {
                        for (const auto &rect : gridRects[y * numCellsX + x]) {
                            if (!CollisionUtil::checkRectCollision(bounds, rect)) continue;
                            for (const auto &[circle, range, hash, spacing] : projectedCircles) {
                                if (CollisionUtil::checkRectCircleCollision(rect, circle)) return 1;
                            }
                        }
                    }
                    for (const auto &other : gridCircles[y * numCellsX + x]) {
                        if (!CollisionUtil::checkRectCircleCollision(bounds, other)) continue;
                        for (const auto &[circle, range, hash, spacing] : projectedCircles) {
                            if (CollisionUtil::checkCircleCollision(circle, other)) return 1;
                        }
                    }
                }
            }
        }
        if (shareCells) {
            for (int16_t y = firstRange.yMin; y <= firstRange.yMax; y++) {
                for (int16_t x = firstRange.xMin; x <= firstRange.xMax; x++) {
                    auto &cell = gridCircles[y * numCellsX + x];
                    if (cell.capacity() < cell.size() + projectedCircles.size()) {
                        cell.reserve(std::max(cell.size() + projectedCircles.size(), cell.capacity() * 2));
                    }
                    for (const auto &[circle, indexRange, contentHash, symbolSpacing] : projectedCircles) {
                        cell.push_back(circle);
                    }
                }
            }
            for (const auto &[circle, indexRange, contentHash, symbolSpacing] : projectedCircles) {
                if (contentHash != 0 && symbolSpacing > 0) {
                    spacedCircles[contentHash].push_back(circle);
                }
            }
            return 0;
        }

        for (const auto &[projectedCircle, indexRange, contentHash, symbolSpacing] : projectedCircles) {
            for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
                for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                    if (!gridRects.empty()) {
                        for (const auto &rect : gridRects[y * numCellsX + x]) {
                            if (CollisionUtil::checkRectCircleCollision(rect, projectedCircle)) {
                                return 1;
                            }
                        }
                    }
                    for (const auto &circle : gridCircles[y * numCellsX + x]) {
                        if (CollisionUtil::checkCircleCollision(projectedCircle, circle)) {
                            return 1;
                        }
                    }
                }
            }
        }

        for (const auto &[projectedCircle, indexRange, contentHash, symbolSpacing]: projectedCircles) {
            for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
                for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                    auto &cell = gridCircles[y * numCellsX + x];
                    if (cell.empty()) {
                        cell.reserve(projectedCircles.size());
                    }
                    cell.push_back(projectedCircle);
                }
            }
            if (contentHash != 0 && symbolSpacing > 0) {
                spacedCircles[contentHash].push_back(projectedCircle);
            }
        }

        return 0;
    }

    uint8_t checkCirclesInsertAlways(const std::vector<std::tuple<CircleD, IndexRange, size_t, int16_t>> &projectedCircles) {
        bool colliding = false;
        for (const auto &[projectedCircle, indexRange, contentHash, symbolSpacing]: projectedCircles) {
            for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
                for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                    if (!colliding) {
                        if (!gridRects.empty()) {
                            for (const auto &rect: gridRects[y * numCellsX + x]) {
                                if (CollisionUtil::checkRectCircleCollision(rect, projectedCircle)) {
                                    colliding = true;
                                }
                            }
                        }
                        for (const auto &circle: gridCircles[y * numCellsX + x]) {
                            if (CollisionUtil::checkCircleCollision(projectedCircle, circle)) {
                                colliding = true;
                            }
                        }
                    }
                }
            }
        }

        // Check the complete label before inserting any of its glyphs to avoid self-collisions.
        for (const auto &[projectedCircle, indexRange, contentHash, symbolSpacing]: projectedCircles) {
            for (int16_t y = indexRange.yMin; y <= indexRange.yMax; y++) {
                for (int16_t x = indexRange.xMin; x <= indexRange.xMax; x++) {
                    auto &cell = gridCircles[y * numCellsX + x];
                    if (cell.empty()) {
                        cell.reserve(projectedCircles.size());
                    }
                    cell.push_back(projectedCircle);
                }
            }
            if (contentHash != 0 && symbolSpacing > 0) {
                spacedCircles[contentHash].push_back(projectedCircle);
            }
        }

        return colliding ? 1 : 0;
    }

    /**
     * Get index range for a projected rectangle
     */
    IndexRange getIndexRangeForRectangle(const RectD &rectangle) {
        IndexRange result;
        if (rectangle.x + rectangle.width < minScreen || rectangle.x >= maxScreenX ||
            rectangle.y + rectangle.height < minScreen || rectangle.y >= maxScreenY) return result;
        result.addXIndex(std::floor(std::clamp(rectangle.x * inverseCellSize, limitLow, limitHigh)) + numCellsPadding, numCellsX - 1);
        result.addXIndex(std::floor(std::clamp(rectangle.x + rectangle.width, limitLow, limitHigh) * inverseCellSize) + numCellsPadding, numCellsX - 1);
        result.addYIndex(std::floor(std::clamp(rectangle.y * inverseCellSize, limitLow, limitHigh)) + numCellsPadding, numCellsY - 1);
        result.addYIndex(std::floor(std::clamp(rectangle.y + rectangle.height, limitLow, limitHigh) * inverseCellSize) + numCellsPadding, numCellsY - 1);
        return result;
    }

    /**
     * Get index range for a projected circle
     */
    IndexRange getIndexRangeForCircle(const CircleD &circle) {
        IndexRange result;
        if (circle.x + circle.radius < minScreen || circle.x - circle.radius >= maxScreenX ||
            circle.y + circle.radius < minScreen || circle.y - circle.radius >= maxScreenY) return result;
        // May include unnecessary corner grid cells
        result.addXIndex(std::floor(std::clamp(circle.x - circle.radius, limitLow, limitHigh) * inverseCellSize) + numCellsPadding, numCellsX - 1);
        result.addXIndex(std::floor(std::clamp(circle.x + circle.radius, limitLow, limitHigh) * inverseCellSize) + numCellsPadding, numCellsX - 1);
        result.addYIndex(std::floor(std::clamp(circle.y - circle.radius, limitLow, limitHigh) * inverseCellSize) + numCellsPadding, numCellsY - 1);
        result.addYIndex(std::floor(std::clamp(circle.y + circle.radius, limitLow, limitHigh) * inverseCellSize) + numCellsPadding, numCellsY - 1);
        return result;
    }

    // TODO: use smart calculations to define grid number on initialize (e.g. with first insertion o.s.)
    const static int16_t numCellsMinDim = 32;
    // ceil(0.2 * numCellsMinDim): cover the negative-side screen padding.
    static constexpr int16_t numCellsPadding = 7;

    static constexpr double limitLow = std::numeric_limits<int16_t>::min();
    static constexpr double limitHigh = std::numeric_limits<int16_t>::max();

    std::vector<double> vpMatrix;
    double sinNegGridAngle, cosNegGridAngle;
    double cellSize;
    double inverseCellSize;
    double minScreen, maxScreenX, maxScreenY;
    int16_t numCellsX;
    int16_t numCellsY;
    double halfWidth;
    double halfHeight;
public:
    std::vector<std::vector<RectD>> gridRects;
    std::vector<std::vector<CircleD>> gridCircles;
    std::unordered_map<size_t, std::vector<std::pair<RectD, Vec2D>>> spacedRects;
    std::unordered_map<size_t, std::vector<CircleD>> spacedCircles;

    bool alwaysInsert = false;
    bool is3d;

    Vec3D origin;
    Vec3D cameraPosition;

    // borrowed CPU depth snapshot; the owner (Tiled2dMapVectorLayer) keeps it alive for the
    // synchronous collision pass
    const float *depthBuffer = nullptr;
    Vec2I depthBufferSize = Vec2I(0, 0);
    LogarithmicDepthSettings logarithmicDepthSettings;

    Vec4D temp1 = Vec4D(0, 0, 0, 0);
    Vec4D temp2 = Vec4D(0, 0, 0, 0);
    std::vector<std::tuple<CircleD, IndexRange, size_t, int16_t>> projectedCircleBuffer;
    // Shared by sequential symbol submissions; never used as storage for projected circles.
    std::vector<CollisionCircleD> circleSubmissionBuffer;
};
