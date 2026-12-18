/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Tiled2dMapElevationProvider.h"
#include <algorithm>
#include <limits>

Tiled2dMapElevationProvider::Tiled2dMapElevationProvider(
    const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper, double exaggeration,
    RasterDemEncoding encoding)
    : exaggeration(exaggeration)
    , encoding(encoding)
    , conversionHelper(conversionHelper) {}

void Tiled2dMapElevationProvider::onTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &currentTiles) {
    // CPU grids arrive from Tiled2dMapRasterDemSource with tile updates.
    std::vector<TileEntry> newTiles;
    for (auto it = currentTiles.begin(); it != currentTiles.end(); it++) {
        const auto texture = it->elevationTextureHolder ? it->elevationTextureHolder : it->textureHolder;
        if (!texture) {
            continue;
        }
        newTiles.push_back(TileEntry{it->tileInfo.tileInfo, texture, it->cpuElevationGrid});
    }
    std::sort(newTiles.begin(), newTiles.end(), [](const auto &a, const auto &b) {
        return a.info.zoomIdentifier != b.info.zoomIdentifier ? a.info.zoomIdentifier > b.info.zoomIdentifier : a.info < b.info;
    });

    std::lock_guard<std::mutex> lock(mutex);
    // Tile notifications also carry imagery/fade changes. They do not invalidate DEM profiles.
    const bool unchanged = tiles.size() == newTiles.size() && std::equal(tiles.begin(), tiles.end(), newTiles.begin(), [](const auto &a, const auto &b) {
        return a.info == b.info && a.info.bounds == b.info.bounds && a.grid == b.grid;
    });
    if (!unchanged) {
        ++revision;
        if (addsFinerData(tiles, newTiles)) ++selectionRevision;
    }
    tiles = std::move(newTiles);
}

bool Tiled2dMapElevationProvider::addsFinerData(const std::vector<TileEntry> &before, const std::vector<TileEntry> &after) {
    auto overlaps = [](const RectCoord &a, const RectCoord &b) {
        const double aMinX = std::min(a.topLeft.x, a.bottomRight.x), aMaxX = std::max(a.topLeft.x, a.bottomRight.x);
        const double aMinY = std::min(a.topLeft.y, a.bottomRight.y), aMaxY = std::max(a.topLeft.y, a.bottomRight.y);
        const double bMinX = std::min(b.topLeft.x, b.bottomRight.x), bMaxX = std::max(b.topLeft.x, b.bottomRight.x);
        const double bMinY = std::min(b.topLeft.y, b.bottomRight.y), bMaxY = std::max(b.topLeft.y, b.bottomRight.y);
        return aMinX < bMaxX && bMinX < aMaxX && aMinY < bMaxY && bMinY < aMaxY;
    };
    for (const auto &tile : after) {
        if (!tile.grid) continue;
        // A refreshed tile with new heights replaces what the selection read from it.
        const auto same = std::find_if(before.begin(), before.end(), [&](const auto &old) { return old.info == tile.info; });
        if (same != before.end() && same->grid && same->grid != tile.grid) return true;
        // A tile counts as finer data unless an equally fine or finer grid already covered part of it.
        const bool known = std::any_of(before.begin(), before.end(), [&](const auto &old) {
            return old.grid && old.info.zoomIdentifier >= tile.info.zoomIdentifier && overlaps(old.info.bounds, tile.info.bounds);
        });
        if (!known) return true;
    }
    return false;
}

int32_t Tiled2dMapElevationProvider::getFinestZoomIdentifier() const {
    std::lock_guard<std::mutex> lock(mutex);
    return tiles.empty() ? -1 : tiles.front().info.zoomIdentifier;
}

uint64_t Tiled2dMapElevationProvider::getRevision() const {
    std::lock_guard<std::mutex> lock(mutex);
    return revision;
}

uint64_t Tiled2dMapElevationProvider::getSelectionRevision() const {
    std::lock_guard<std::mutex> lock(mutex);
    return selectionRevision;
}

std::vector<ElevationTileReference> Tiled2dMapElevationProvider::getElevationTiles() const {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<ElevationTileReference> result;
    for (const auto &tile : tiles) {
        if (tile.grid) {
            result.push_back({tile.texture, tile.info.bounds, RectD(0, 0, 1, 1), tile.grid,
                              getDecodeFactors(), getDecodeBaseShift()});
        }
    }
    return result;
}

std::shared_ptr<CpuElevationGrid> Tiled2dMapElevationProvider::decodeGrid(const std::shared_ptr<TextureHolderInterface> &textureHolder,
                                                                          const ::Vec3D &decodeFactors, double decodeBaseShift) {
    if (!textureHolder) {
        return nullptr;
    }
    const auto bytes = textureHolder->getTextureRgbaBytes();
    if (bytes.len() == 0) {
        return nullptr;
    }
    const int w = textureHolder->getTextureWidth();
    const int h = textureHolder->getTextureHeight();
    if (w <= 0 || h <= 0 || bytes.len() / 4 / static_cast<size_t>(w) < static_cast<size_t>(h)) {
        return nullptr;
    }
    return std::make_shared<CpuElevationGrid>(bytes, w, h, decodeFactors, decodeBaseShift);
}

::Vec3D Tiled2dMapElevationProvider::decodeFactors() const {
    // per-channel meter factors of the encodings, scaled by 255 for normalized samples.
    // The mapbox branch below hardcodes the same formula as decodePackedElevationMeters in
    // maps-core/ios/graphics/Shader/Metal/Common.metal and decodeElevation in
    // maps-core/android/src/main/cpp/graphics/shader/ElevationInterpolationShaderOpenGl.cpp --
    // keep those two in sync if this one ever changes.
    const double scale = exaggeration / 6378137.0; // meters -> unit sphere radii
    if (encoding == RasterDemEncoding::TERRARIUM) {
        // meters = (r * 256 + g + b / 256) - 32768, channels 0-255
        return Vec3D(256.0 * 255.0 * scale, 255.0 * scale, (255.0 / 256.0) * scale);
    }
    // mapbox: meters = (r * 256 * 256 + g * 256 + b) * 0.1 - 10000, channels 0-255
    return Vec3D(6553.6 * 255.0 * scale, 25.6 * 255.0 * scale, 0.1 * 255.0 * scale);
}

double Tiled2dMapElevationProvider::decodeShift() const {
    const double scale = exaggeration / 6378137.0;
    return (encoding == RasterDemEncoding::TERRARIUM ? 32768.0 : 10000.0) * scale;
}

::Vec3F Tiled2dMapElevationProvider::getDecodeFactors() const {
    const auto factors = decodeFactors();
    return Vec3F(static_cast<float>(factors.x), static_cast<float>(factors.y), static_cast<float>(factors.z));
}

float Tiled2dMapElevationProvider::getDecodeBaseShift() const {
    return static_cast<float>(decodeShift());
}

std::optional<ElevationTileReference> Tiled2dMapElevationProvider::getElevationFor(const ::RectCoord &bounds) const {
    // tolerance for tiles sharing an edge with the queried bounds
    constexpr double eps = 1e-6;

    std::lock_guard<std::mutex> lock(mutex);
    if (tiles.empty()) {
        return std::nullopt;
    }
    // all elevation tiles share the source's coordinate system: convert the query bounds once
    const auto converted = conversionHelper->convertRect(tiles.front().info.bounds.topLeft.systemIdentifier, bounds);
    for (const auto &tile : tiles) {
        const auto &tileInfo = tile.info;

        const double width = tileInfo.bounds.bottomRight.x - tileInfo.bounds.topLeft.x;
        const double height = tileInfo.bounds.bottomRight.y - tileInfo.bounds.topLeft.y;
        if (width == 0.0 || height == 0.0) {
            continue;
        }

        const double u0 = (converted.topLeft.x - tileInfo.bounds.topLeft.x) / width;
        const double v0 = (converted.topLeft.y - tileInfo.bounds.topLeft.y) / height;
        const double u1 = (converted.bottomRight.x - tileInfo.bounds.topLeft.x) / width;
        const double v1 = (converted.bottomRight.y - tileInfo.bounds.topLeft.y) / height;

        if (std::min(u0, u1) < -eps || std::min(v0, v1) < -eps || std::max(u0, u1) > 1.0 + eps ||
            std::max(v0, v1) > 1.0 + eps) {
            continue;
        }

        return ElevationTileReference{tile.texture, tileInfo.bounds, RectD(u0, v0, u1 - u0, v1 - v0), tile.grid,
                                      getDecodeFactors(), getDecodeBaseShift()};
    }
    return std::nullopt;
}

std::vector<double> Tiled2dMapElevationProvider::sampleElevations(const std::vector<Coord> &coordinates) const {
    std::vector<double> heights(coordinates.size(), std::numeric_limits<double>::quiet_NaN());
    std::lock_guard<std::mutex> lock(mutex);
    for (size_t i = 0; i < coordinates.size(); ++i) {
        if (const auto sample = sampleElevationLocked(coordinates[i])) {
            heights[i] = sample->meters;
        }
    }
    return heights;
}

std::optional<Tiled2dMapElevationProvider::ElevationSample> Tiled2dMapElevationProvider::sampleElevation(const Coord &coordinate) const {
    std::lock_guard<std::mutex> lock(mutex);
    return sampleElevationLocked(coordinate);
}

std::optional<Tiled2dMapElevationProvider::ElevationSample> Tiled2dMapElevationProvider::sampleElevationLocked(const Coord &coordinate) const {
    if (tiles.empty()) return std::nullopt;
    const auto p = conversionHelper->convert(tiles.front().info.bounds.topLeft.systemIdentifier, coordinate);
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) return std::nullopt;
    for (const auto &tile : tiles) {
        if (!tile.grid || !tile.grid->valid()) continue;
        const auto &bounds = tile.info.bounds;
        const double width = bounds.bottomRight.x - bounds.topLeft.x;
        const double height = bounds.bottomRight.y - bounds.topLeft.y;
        if (width == 0 || height == 0) continue;
        const double u = (p.x - bounds.topLeft.x) / width;
        const double v = (p.y - bounds.topLeft.y) / height;
        if (u < -1e-6 || u > 1 + 1e-6 || v < -1e-6 || v > 1 + 1e-6) continue;
        const double value = tile.grid->sample(u, v) * 6378137.0;
        if (std::isfinite(value)) {
            return ElevationSample{value, tile.info.zoomIdentifier};
        }
    }
    return std::nullopt;
}
