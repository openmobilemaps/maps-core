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

#include "CoordinateSystemIdentifiers.h"
#include "Tiled2dMapElevationProvider.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

/**
 * Terrain horizon around a pose eye, traced through the loaded DEM tiles. For each azimuth bin it
 * keeps the steepest elevation tangent of the terrain closer than each distance step. Ground whose
 * highest point stays below that horizon in every bin it spans is hidden behind nearer terrain and
 * cannot get a pixel.
 *
 * Works in web mercator layer units around the eye: distances are layer distances scaled by the
 * ground scale at the eye, for occluders and tested tiles alike. Bins are traced lazily, so a pose
 * only pays for the directions its tiles cover.
 */
class TerrainHorizon {
  public:
    static constexpr int binCount = 720; // 0.5 degrees
    static constexpr double firstRadiusMeters = 10.0;
    static constexpr double radiusGrowth = 1.05;

    /**
     * Resets the horizon for an eye. Tiles come finest first, as the elevation provider lists them.
     * earthRadiusMeters drops distant terrain by the earth's curvature; 0 keeps the ground flat.
     */
    void reset(const std::vector<ElevationTileReference> &tiles, double eyeX, double eyeY, double eyeHeightMeters,
               double groundMetersPerLayerUnit, double maxDistanceMeters, double earthRadiusMeters) {
        this->eyeX = eyeX;
        this->eyeY = eyeY;
        this->eyeHeightMeters = eyeHeightMeters;
        this->groundMetersPerLayerUnit = groundMetersPerLayerUnit;
        this->earthRadiusMeters = earthRadiusMeters;
        radiusCount = maxDistanceMeters > firstRadiusMeters
                          ? static_cast<int>(std::ceil(std::log(maxDistanceMeters / firstRadiusMeters) / std::log(radiusGrowth))) + 1
                          : 1;
        cumulative.assign(size_t(binCount) * size_t(radiusCount + 1), 0.0f);
        traced.assign(binCount, false);
        index.clear();
        levels.clear();
        valid = false;
        // The index points into this copy.
        ownedTiles = tiles;
        for (const auto &tile : ownedTiles) {
            if (!tile.cpuGrid || !tile.cpuGrid->valid() ||
                tile.tileBounds.topLeft.systemIdentifier != CoordinateSystemIdentifiers::EPSG3857()) {
                continue;
            }
            const double width = std::abs(tile.tileBounds.bottomRight.x - tile.tileBounds.topLeft.x);
            if (width <= 0) continue;
            const int level = static_cast<int>(std::lround(std::log2(worldWidth / width)));
            if (level < 0 || level > 30) continue;
            const double levelWidth = worldWidth / double(1 << level);
            const double minX = std::min(tile.tileBounds.topLeft.x, tile.tileBounds.bottomRight.x);
            const double maxY = std::max(tile.tileBounds.topLeft.y, tile.tileBounds.bottomRight.y);
            const auto x = static_cast<int64_t>(std::floor((minX + worldWidth / 2) / levelWidth + 0.5));
            const auto y = static_cast<int64_t>(std::floor((worldWidth / 2 - maxY) / levelWidth + 0.5));
            // Finest first: keep the first tile listed for a key.
            if (index.emplace(key(level, x, y), &tile).second) {
                levels.insert(level);
            }
        }
        valid = !index.empty() && groundMetersPerLayerUnit > 0;
    }

    bool isValid() const { return valid; }

    /**
     * True if ground spanning the azimuths [azimuthMin, azimuthMax] (radians, clockwise from north,
     * azimuthMax - azimuthMin < pi) between nearestMeters and farthestMeters, no higher than
     * maxHeightMeters, stays below the terrain in front of it by at least tangentMargin.
     */
    bool isBelowHorizon(double azimuthMin, double azimuthMax, double nearestMeters, double farthestMeters,
                        double maxHeightMeters, double tangentMargin) {
        if (!valid || nearestMeters <= firstRadiusMeters) return false;
        // Steepest tangent the ground can reach: (h - eye) / d - d / 2R peaks at the near edge for
        // ground above the eye, otherwise possibly further out where curvature takes over.
        const double rise = maxHeightMeters - eyeHeightMeters;
        auto tangentAt = [&](double d) { return rise / d - (earthRadiusMeters > 0 ? d / (2.0 * earthRadiusMeters) : 0.0); };
        double groundTangent = std::max(tangentAt(nearestMeters), tangentAt(farthestMeters));
        if (rise < 0 && earthRadiusMeters > 0) {
            const double peak = std::clamp(std::sqrt(-2.0 * earthRadiusMeters * rise), nearestMeters, farthestMeters);
            groundTangent = std::max(groundTangent, tangentAt(peak));
        } else if (rise < 0) {
            groundTangent = std::max(groundTangent, tangentAt(farthestMeters));
        }
        const int count = depthBefore(nearestMeters);
        if (count == 0) return false;
        const double binWidth = 2.0 * M_PI / binCount;
        const auto firstBin = static_cast<int64_t>(std::floor(azimuthMin / binWidth));
        const auto lastBin = static_cast<int64_t>(std::floor(azimuthMax / binWidth));
        for (int64_t b = firstBin; b <= lastBin; ++b) {
            const int bin = static_cast<int>(((b % binCount) + binCount) % binCount);
            if (!traced[bin]) trace(bin);
            if (groundTangent + tangentMargin >= cumulative[size_t(bin) * size_t(radiusCount + 1) + size_t(count)]) {
                return false;
            }
        }
        return true;
    }

    /**
     * Highest DEM texel under bounds in the finest loaded DEM tile that covers them, in meters.
     * Falls back to the tile's whole range when the footprint holds too many texels to scan.
     */
    static std::optional<double> maxHeight(const Tiled2dMapElevationProvider &provider, const RectCoord &bounds) {
        const auto reference = provider.getElevationFor(bounds);
        if (!reference || !reference->cpuGrid || !reference->cpuGrid->valid()) return std::nullopt;
        const auto &uv = reference->uvRect;
        const double result = reference->cpuGrid->maxElevationIn(uv.x, uv.y, uv.x + uv.width, uv.y + uv.height);
        if (!std::isfinite(result)) return std::nullopt;
        return result * earthRadius;
    }

  private:
    static constexpr double earthRadius = 6378137.0; // DEM grids store heights in earth radii
    static constexpr double worldWidth = 2.0 * M_PI * 6378137.0;

    static uint64_t key(int level, int64_t x, int64_t y) {
        return (uint64_t(level) << 58) ^ (uint64_t(x & 0x1FFFFFFF) << 29) ^ uint64_t(y & 0x1FFFFFFF);
    }

    // Number of distance steps closer than distanceMeters.
    int depthBefore(double distanceMeters) const {
        if (distanceMeters <= firstRadiusMeters) return 0;
        const int steps = static_cast<int>(std::ceil(std::log(distanceMeters / firstRadiusMeters) / std::log(radiusGrowth)));
        return std::clamp(steps, 0, radiusCount);
    }

    double heightAt(double x, double y, int &levelHint) const {
        auto lookup = [&](int level) -> double {
            const double levelWidth = worldWidth / double(1 << level);
            const auto tx = static_cast<int64_t>(std::floor((x + worldWidth / 2) / levelWidth));
            const auto ty = static_cast<int64_t>(std::floor((worldWidth / 2 - y) / levelWidth));
            const auto it = index.find(key(level, tx, ty));
            if (it == index.end()) return std::numeric_limits<double>::quiet_NaN();
            const auto &bounds = it->second->tileBounds;
            const double u = (x - bounds.topLeft.x) / (bounds.bottomRight.x - bounds.topLeft.x);
            const double v = (y - bounds.topLeft.y) / (bounds.bottomRight.y - bounds.topLeft.y);
            return it->second->cpuGrid->sample(u, v) * earthRadius;
        };
        // Walking outwards the loaded level mostly stays or gets coarser: start at the last hit, then
        // prefer any finer level that also covers the point, like the provider's finest-first order.
        auto start = levels.lower_bound(levelHint);
        if (start == levels.end()) start = std::prev(levels.end());
        double value = std::numeric_limits<double>::quiet_NaN();
        auto hit = levels.end();
        for (auto level = std::make_reverse_iterator(std::next(start)); level != levels.rend(); ++level) {
            value = lookup(*level);
            if (std::isfinite(value)) {
                hit = std::prev(level.base());
                break;
            }
        }
        if (hit == levels.end()) {
            // Nothing at or below the hint; only finer levels can still cover the point.
            for (auto level = std::next(start); level != levels.end(); ++level) {
                value = lookup(*level);
                if (std::isfinite(value)) {
                    levelHint = *level;
                    return value;
                }
            }
            return std::numeric_limits<double>::quiet_NaN();
        }
        // A level without a tile here does not rule out a finer one that has one.
        for (auto finer = std::next(hit); finer != levels.end(); ++finer) {
            const double finerValue = lookup(*finer);
            if (!std::isfinite(finerValue)) continue;
            value = finerValue;
            hit = finer;
        }
        levelHint = *hit;
        return value;
    }

    // Traces the bin's two edges and its center and keeps the lowest horizon of the three per
    // step, so a narrow ridge on one ray does not hide ground the bin's other azimuths still see.
    void trace(int bin) {
        traced[bin] = true;
        float *row = &cumulative[size_t(bin) * size_t(radiusCount + 1)];
        std::fill(row, row + radiusCount + 1, std::numeric_limits<float>::infinity());
        for (const double offset : {0.0, 0.5, 1.0}) {
            const double azimuth = (bin + offset) * 2.0 * M_PI / binCount;
            const double dx = std::sin(azimuth) / groundMetersPerLayerUnit;
            const double dy = std::cos(azimuth) / groundMetersPerLayerUnit;
            float steepest = -std::numeric_limits<float>::infinity();
            row[0] = steepest;
            int levelHint = levels.empty() ? 0 : *levels.rbegin();
            double radius = firstRadiusMeters;
            for (int k = 0; k < radiusCount; ++k, radius *= radiusGrowth) {
                const double height = heightAt(eyeX + dx * radius, eyeY + dy * radius, levelHint);
                if (std::isfinite(height)) {
                    const double tangent =
                        (height - eyeHeightMeters) / radius - (earthRadiusMeters > 0 ? radius / (2.0 * earthRadiusMeters) : 0.0);
                    steepest = std::max(steepest, static_cast<float>(tangent));
                }
                row[k + 1] = std::min(row[k + 1], steepest);
            }
        }
    }

    bool valid = false;
    double eyeX = 0, eyeY = 0, eyeHeightMeters = 0, groundMetersPerLayerUnit = 1, earthRadiusMeters = 0;
    int radiusCount = 0;
    std::vector<float> cumulative; // binCount x (radiusCount + 1): steepest tangent before step k
    std::vector<bool> traced;
    std::vector<ElevationTileReference> ownedTiles;
    std::unordered_map<uint64_t, const ElevationTileReference *> index;
    std::set<int> levels;
};
