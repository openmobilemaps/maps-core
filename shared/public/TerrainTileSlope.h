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

#include "RectCoord.h"
#include "Tiled2dMapElevationProvider.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

/**
 * Height range and surface gradients of one tile, sampled from the finest loaded DEM tile that
 * covers it. Draped imagery is projected straight down, so on a slope each texel stretches by
 * 1/cos(slope) along the gradient; the gradients tell the tile selection where that stretch
 * faces the eye.
 */
struct TerrainTileSlope {
    static constexpr int cellsPerSide = 8;
    static constexpr int cellCount = cellsPerSide * cellsPerSide;

    struct Cell {
        double x = 0;     // cell center in layer units
        double y = 0;     // cell center in layer units
        double z = 0;     // mean height in meters
        double dzdx = 0;  // meters per ground meter along the layer x axis
        double dzdy = 0;  // meters per ground meter along the layer y axis
    };

    double minHeight = 0;
    double maxHeight = 0;
    std::array<Cell, cellCount> cells{};

    /**
     * Samples the tile on a (cellsPerSide + 1)² grid. groundMetersPerLayerUnit converts layer
     * distances to ground meters at the tile. Returns nothing while no DEM tile with CPU data
     * covers the bounds.
     */
    static std::optional<TerrainTileSlope> sample(const Tiled2dMapElevationProvider &provider, const RectCoord &bounds,
                                                  double groundMetersPerLayerUnit) {
        const auto reference = provider.getElevationFor(bounds);
        if (!reference || !reference->cpuGrid || !reference->cpuGrid->valid()) return std::nullopt;
        constexpr int samplesPerSide = cellsPerSide + 1;
        constexpr double earthRadiusMeters = 6378137.0;
        std::array<double, samplesPerSide * samplesPerSide> heights{};
        TerrainTileSlope result;
        result.minHeight = std::numeric_limits<double>::infinity();
        result.maxHeight = -std::numeric_limits<double>::infinity();
        const auto &uv = reference->uvRect;
        for (int j = 0; j < samplesPerSide; ++j) {
            for (int i = 0; i < samplesPerSide; ++i) {
                const double fx = double(i) / cellsPerSide, fy = double(j) / cellsPerSide;
                const double h = reference->cpuGrid->sample(uv.x + fx * uv.width, uv.y + fy * uv.height) * earthRadiusMeters;
                if (!std::isfinite(h)) return std::nullopt;
                heights[j * samplesPerSide + i] = h;
                result.minHeight = std::min(result.minHeight, h);
                result.maxHeight = std::max(result.maxHeight, h);
            }
        }
        const double cellWidth = (bounds.bottomRight.x - bounds.topLeft.x) / cellsPerSide;
        const double cellHeight = (bounds.bottomRight.y - bounds.topLeft.y) / cellsPerSide;
        const double cellWidthMeters = cellWidth * groundMetersPerLayerUnit;
        const double cellHeightMeters = cellHeight * groundMetersPerLayerUnit;
        if (cellWidthMeters == 0 || cellHeightMeters == 0) return std::nullopt;
        for (int j = 0; j < cellsPerSide; ++j) {
            for (int i = 0; i < cellsPerSide; ++i) {
                const double h00 = heights[j * samplesPerSide + i], h10 = heights[j * samplesPerSide + i + 1];
                const double h01 = heights[(j + 1) * samplesPerSide + i], h11 = heights[(j + 1) * samplesPerSide + i + 1];
                auto &cell = result.cells[j * cellsPerSide + i];
                cell.x = bounds.topLeft.x + (i + 0.5) * cellWidth;
                cell.y = bounds.topLeft.y + (j + 0.5) * cellHeight;
                cell.z = (h00 + h10 + h01 + h11) * 0.25;
                cell.dzdx = ((h10 + h11) - (h00 + h01)) * 0.5 / cellWidthMeters;
                cell.dzdy = ((h01 + h11) - (h00 + h10)) * 0.5 / cellHeightMeters;
            }
        }
        return result;
    }

    /**
     * Factor (≤ 1) by which the horizontal texel size must shrink so that the cells show no texel
     * larger than the baseline, which assumes a surface facing the eye without stretch. A cell
     * whose slope faces the eye needs cos(slope) / |slope tangent across the view ray|. The
     * steepest cells of a large tile are often small gullies; `tolerance` is the share of cells
     * allowed to stay below the target so they do not refine the whole tile.
     */
    double texelSizeFactor(double eyeX, double eyeY, double eyeZ, double groundMetersPerLayerUnit, double minimumFactor,
                           double tolerance) const {
        std::array<double, cellCount> factors;
        for (size_t index = 0; index < cells.size(); ++index) {
            const auto &cell = cells[index];
            factors[index] = 1.0;
            const double gradient = std::hypot(cell.dzdx, cell.dzdy);
            if (gradient < 0.05) continue; // < 3°: no measurable stretch
            const double cosSlope = 1.0 / std::sqrt(1.0 + gradient * gradient);
            // Uphill tangent of the surface along the gradient.
            const double tx = cell.dzdx / gradient * cosSlope, ty = cell.dzdy / gradient * cosSlope;
            const double tz = gradient * cosSlope;
            double rx = (cell.x - eyeX) * groundMetersPerLayerUnit, ry = (cell.y - eyeY) * groundMetersPerLayerUnit;
            double rz = cell.z - eyeZ;
            const double rayLength = std::sqrt(rx * rx + ry * ry + rz * rz);
            if (rayLength <= 0) continue;
            rx /= rayLength, ry /= rayLength, rz /= rayLength;
            const double along = tx * rx + ty * ry + tz * rz;
            const double across = std::sqrt(std::max(0.0, 1.0 - along * along));
            factors[index] = std::min(1.0, cosSlope / std::max(across, 1e-3));
        }
        const auto rank = static_cast<size_t>(std::clamp(tolerance, 0.0, 1.0) * (cellCount - 1));
        std::nth_element(factors.begin(), factors.begin() + rank, factors.end());
        return std::max(minimumFactor, factors[rank]);
    }

    /**
     * Compression of draped texels along the view ray, 1 / |cos| of the angle between a cell's
     * surface normal and the ray from the eye: 1 for a surface facing the eye, large for ground
     * seen at a grazing angle. Only the cells near the tile's closest cell count (within
     * `nearRangeFactor` times its distance plus one cell), because the selection sizes the tile for
     * its nearest part. Returns the `quantile` of their compressions, or nothing without cells.
     */
    std::optional<double> nearCompression(double eyeX, double eyeY, double eyeZ, double groundMetersPerLayerUnit, double nearRangeFactor,
                                          double quantile) const {
        std::array<double, cellCount> distances;
        double closest = std::numeric_limits<double>::infinity();
        for (size_t index = 0; index < cells.size(); ++index) {
            const auto &cell = cells[index];
            const double rx = (cell.x - eyeX) * groundMetersPerLayerUnit, ry = (cell.y - eyeY) * groundMetersPerLayerUnit;
            distances[index] = std::sqrt(rx * rx + ry * ry + (cell.z - eyeZ) * (cell.z - eyeZ));
            closest = std::min(closest, distances[index]);
        }
        if (!std::isfinite(closest)) return std::nullopt;
        const double cellSize = std::abs(cells[1].x - cells[0].x) * groundMetersPerLayerUnit;
        const double nearLimit = closest * nearRangeFactor + cellSize;
        std::array<double, cellCount> compressions;
        size_t count = 0;
        for (size_t index = 0; index < cells.size(); ++index) {
            const auto &cell = cells[index];
            const double length = distances[index];
            if (length > nearLimit || length <= 0) continue;
            const double rx = (cell.x - eyeX) * groundMetersPerLayerUnit / length;
            const double ry = (cell.y - eyeY) * groundMetersPerLayerUnit / length;
            const double rz = (cell.z - eyeZ) / length;
            // Upward normal (-dz/dx, -dz/dy, 1), normalized.
            const double normalLength = std::sqrt(1.0 + cell.dzdx * cell.dzdx + cell.dzdy * cell.dzdy);
            const double cosine = std::abs(-cell.dzdx * rx - cell.dzdy * ry + rz) / normalLength;
            compressions[count++] = 1.0 / std::max(cosine, 1e-4);
        }
        if (count == 0) return std::nullopt;
        const auto rank = static_cast<size_t>(std::clamp(quantile, 0.0, 1.0) * (count - 1));
        std::nth_element(compressions.begin(), compressions.begin() + rank, compressions.begin() + count);
        return compressions[rank];
    }

    /**
     * Root mean square deviation of the cell gradients from their mean: 0 on a plane (flat or
     * evenly tilted), larger where the ground bends within the tile. A plane shows one compression
     * along the view ray everywhere, so its draped texels can coarsen predictably.
     */
    double gradientSpread() const {
        double meanX = 0, meanY = 0;
        for (const auto &cell : cells) {
            meanX += cell.dzdx;
            meanY += cell.dzdy;
        }
        meanX /= cellCount;
        meanY /= cellCount;
        double variance = 0;
        for (const auto &cell : cells) {
            variance += (cell.dzdx - meanX) * (cell.dzdx - meanX) + (cell.dzdy - meanY) * (cell.dzdy - meanY);
        }
        return std::sqrt(variance / cellCount);
    }
};
