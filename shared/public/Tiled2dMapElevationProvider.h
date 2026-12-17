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

#include "CoordinateConversionHelperInterface.h"
#include "RasterDemEncoding.h"
#include "RectCoord.h"
#include "RectD.h"
#include "TextureHolderInterface.h"
#include "Tiled2dMapRasterTileInfo.h"
#include "Vec3D.h"
#include "Vec3F.h"
#include "VectorSet.h"
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

// CPU elevation grid. Texture-backed grids retain RGBA8 pixels and decode only sampled texels.
struct CpuElevationGrid {
private:
    static bool covers(int width, int height, size_t count) {
        return width > 0 && height > 0 && count / static_cast<size_t>(width) >= static_cast<size_t>(height);
    }

public:
    const int width = 0;
    const int height = 0;
    // Explicit heights for CPU-generated grids; empty for texture-backed grids. Row-major.
    const std::vector<float> elevations{};

    CpuElevationGrid() = default;
    CpuElevationGrid(std::vector<float> elevations, int width, int height)
        : width(width), height(height), elevations(std::move(elevations)),
          isValid(covers(width, height, this->elevations.size())) {
        if (isValid) {
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) addToBlock(x, y, elevationAt(size_t(y) * size_t(width) + size_t(x)));
            }
        }
    }

    CpuElevationGrid(djinni::DataRef rgba, int width, int height, const Vec3D &factors, double shift)
        : width(width), height(height), isValid(covers(width, height, rgba.len() / 4)), rgba(std::move(rgba)),
          factors(factors.x / 255.0, factors.y / 255.0, factors.z / 255.0), shift(shift) {
        // DataRef owns the buffer; cache its address to avoid a bridge/mutex lookup per texel.
        pixels = this->rgba->buf();
        pixelCount = this->rgba->len() / 4;
        // Decode the extrema once on tile loading, not during camera updates or by GPU readback.
        for (size_t i = 0; i < pixelCount; ++i) {
            const double value = elevationAt(i);
            measuredBound = std::isfinite(value) ? std::max(measuredBound, std::abs(value)) : std::numeric_limits<double>::infinity();
            if (isValid && i < size_t(width) * size_t(height)) {
                addToBlock(static_cast<int>(i % size_t(width)), static_cast<int>(i / size_t(width)), static_cast<float>(value));
            }
        }
    }

    bool valid() const { return isValid; }

    // Upper bound of the texels a bilinear sample anywhere in the normalized rect [u0, u1] x [v0, v1]
    // can read. Whole blocks of blockSize² texels are compared, so the bound may be higher than the
    // rect's own texels. Infinite where a texel is invalid; NaN for an invalid grid.
    double maxElevationIn(double u0, double v0, double u1, double v1) const {
        if (!isValid || blockColumns == 0) return std::numeric_limits<double>::quiet_NaN();
        const int x0 = std::clamp(static_cast<int>(std::floor(std::min(u0, u1) * width - 0.5)), 0, width - 1);
        const int x1 = std::clamp(static_cast<int>(std::ceil(std::max(u0, u1) * width - 0.5)), 0, width - 1);
        const int y0 = std::clamp(static_cast<int>(std::floor(std::min(v0, v1) * height - 0.5)), 0, height - 1);
        const int y1 = std::clamp(static_cast<int>(std::ceil(std::max(v0, v1) * height - 0.5)), 0, height - 1);
        double result = -std::numeric_limits<double>::infinity();
        for (int by = y0 / blockSize; by <= y1 / blockSize; ++by) {
            for (int bx = x0 / blockSize; bx <= x1 / blockSize; ++bx) {
                result = std::max(result, double(blockMaxima[size_t(by) * size_t(blockColumns) + size_t(bx)]));
            }
        }
        return result;
    }

    float elevationAt(size_t index) const {
        if (!pixels) return elevations[index];
        const auto *rgb = pixels + index * 4;
        return static_cast<float>(rgb[0] * factors.x + rgb[1] * factors.y + rgb[2] * factors.z - shift);
    }

    // Conservative bound without decoding texture texels. Bilinear samples
    // cannot exceed the extrema of their inputs.
    double absoluteHeightBound() const {
        if (pixels) return 255.0 * (std::abs(factors.x) + std::abs(factors.y) + std::abs(factors.z)) + std::abs(shift);
        double bound = 0;
        for (float height : elevations) {
            if (std::isfinite(height)) bound = std::max(bound, std::abs(double(height)));
        }
        return bound;
    }

    // Actual texel extrema also bound bilinear filtering and blending between field levels.
    double measuredAbsoluteHeightBound() const {
        if (pixels) return measuredBound;
        double bound = 0;
        for (float value : elevations) {
            if (!std::isfinite(value)) return std::numeric_limits<double>::infinity();
            bound = std::max(bound, std::abs(double(value)));
        }
        return bound;
    }

    // sample at a render-system coordinate within the given elevation tile bounds;
    // wraps x into the tile's 2-pi period (matching the gpu-side elevationUvForSpherePosition)
    float sampleAt(double x, double y, const ::RectD &renderRect) const {
        if (renderRect.width == 0.0 || renderRect.height == 0.0) {
            return 0.0f;
        }
        const double centerX = renderRect.x + 0.5 * renderRect.width;
        x -= std::round((x - centerX) / (2.0 * M_PI)) * (2.0 * M_PI);
        return sample((x - renderRect.x) / renderRect.width, (y - renderRect.y) / renderRect.height);
    }

    float sample(double u, double v) const {
        if (!valid()) {
            return 0.0f;
        }
        // Match normalized linear texture sampling on Metal/OpenGL: texels are centered at
        // (i + 0.5) / size, with coordinates outside the first/last centers clamped to the edge.
        const double px = std::max(0.0, std::min((double)(width - 1), u * width - 0.5));
        const double py = std::max(0.0, std::min((double)(height - 1), v * height - 0.5));
        const int x0 = (int)px;
        const int y0 = (int)py;
        const int x1 = std::min(width - 1, x0 + 1);
        const int y1 = std::min(height - 1, y0 + 1);
        const float fx = (float)(px - x0);
        const float fy = (float)(py - y0);
        const float e00 = elevationAt(y0 * width + x0);
        const float e10 = elevationAt(y0 * width + x1);
        const float e01 = elevationAt(y1 * width + x0);
        const float e11 = elevationAt(y1 * width + x1);
        return (e00 * (1.0f - fx) + e10 * fx) * (1.0f - fy) + (e01 * (1.0f - fx) + e11 * fx) * fy;
    }
private:
    const bool isValid = false;
    std::optional<djinni::DataRef> rgba;
    const uint8_t *pixels = nullptr;
    size_t pixelCount = 0;
    double measuredBound = 0;
    // Maxima of blockSize² texel blocks, filled while the constructor decodes every texel anyway.
    static constexpr int blockSize = 8;
    int blockColumns = 0;
    std::vector<float> blockMaxima;
    void addToBlock(int x, int y, float value) {
        if (blockMaxima.empty()) {
            blockColumns = (width + blockSize - 1) / blockSize;
            blockMaxima.assign(size_t(blockColumns) * size_t((height + blockSize - 1) / blockSize),
                               -std::numeric_limits<float>::infinity());
        }
        float &block = blockMaxima[size_t(y / blockSize) * size_t(blockColumns) + size_t(x / blockSize)];
        block = std::isfinite(value) ? std::max(block, value) : std::numeric_limits<float>::infinity();
    }
    const Vec3D factors{0, 0, 0}; // per byte; the constructor divides the normalized-channel factors by 255
    const double shift = 0;
};

struct ElevationTileReference {
    std::shared_ptr<TextureHolderInterface> texture;
    ::RectCoord tileBounds;
    // sub-rect of the elevation texture covering the queried bounds, normalized to [0..1],
    // oriented like the queried bounds (x/y at the query's topLeft)
    ::RectD uvRect;
    // CPU-side elevation grid (may be nullptr if texture is not CPU-readable)
    std::shared_ptr<CpuElevationGrid> cpuGrid;
    // decode parameters mapping a normalized rgb texture sample to an elevation in render
    // system units (including exaggeration): dot(rgb, decodeFactors) - decodeBaseShift
    ::Vec3F decodeFactors = ::Vec3F(0.0f, 0.0f, 0.0f);
    float decodeBaseShift = 0.0f;
};

// Shared, thread-safe access to the currently loaded elevation (raster-dem) tiles of a
// vector layer. Consumers query with their tile bounds and receive the finest loaded
// elevation tile covering them, together with the UV sub-rect mapping into its texture.
class Tiled2dMapElevationProvider {
public:
    Tiled2dMapElevationProvider(const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                                double exaggeration,
                                RasterDemEncoding encoding);

    // Batch sampling in metres, including exaggeration. Missing CPU data is NaN.
    // Reads the live tile set under one lock; never starts tile loading.
    std::vector<double> sampleElevations(const std::vector<Coord> &coordinates) const;

    struct ElevationSample {
        double meters;
        // Zoom identifier of the DEM tile the sample was read from.
        int32_t zoomIdentifier;
    };
    // Single-point variant of sampleElevations() that also reports which DEM level answered,
    // so callers can tell a refinement from a fallback to coarser data. nullopt where NaN.
    std::optional<ElevationSample> sampleElevation(const Coord &coordinate) const;

    void onTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &currentTiles);

    // retains RGBA8 pixels for on-demand CPU elevation decoding;
    // returns nullptr if the texture is not CPU-readable
    static std::shared_ptr<CpuElevationGrid> decodeGrid(const std::shared_ptr<TextureHolderInterface> &textureHolder,
                                                        const ::Vec3D &decodeFactors, double decodeBaseShift);

    std::optional<ElevationTileReference> getElevationFor(const ::RectCoord &bounds) const;

    // Retains the grids for a CPU terrain walk without locking the provider per sample.
    // Finest tiles first, just like getElevationFor(). No texture readback or grid copy.
    std::vector<ElevationTileReference> getElevationTiles() const;

    // Changes whenever the available DEM tiles change, so consumers can refresh cached samples.
    uint64_t getRevision() const;
    // Changes only when a DEM tile adds finer data than the tiles loaded before. Tile selection
    // follows this one: replacing a tile by a coarser one or dropping it must not change the
    // selection, which would load the finer tile again and alternate between both.
    uint64_t getSelectionRevision() const;
    // Zoom identifier of the finest loaded DEM tile, -1 without tiles.
    int32_t getFinestZoomIdentifier() const;

    // Full-precision factors for CPU decoding. Shaders use the float pair below.
    ::Vec3D decodeFactors() const;
    double decodeShift() const;
    // decode parameters mapping a normalized rgb texture sample to an elevation in render
    // system units (including exaggeration): dot(rgb, factors) - baseShift
    ::Vec3F getDecodeFactors() const;
    float getDecodeBaseShift() const;

    const double exaggeration;
    const RasterDemEncoding encoding;

private:
    std::optional<ElevationSample> sampleElevationLocked(const Coord &coordinate) const;

    const std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;

    mutable std::mutex mutex;
    uint64_t revision = 0;
    uint64_t selectionRevision = 0;
    struct TileEntry {
        Tiled2dMapTileInfo info;
        std::shared_ptr<TextureHolderInterface> texture;
        std::shared_ptr<CpuElevationGrid> grid;
    };
    std::vector<TileEntry> tiles;

    static bool addsFinerData(const std::vector<TileEntry> &before, const std::vector<TileEntry> &after);
};
