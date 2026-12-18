/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TerrainHeightField.h"
#include "TessellationSettings.h"
#include "CoordinateConversionHelperInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "GraphicsObjectFactoryInterface.h"
#include "GraphicsObjectInterface.h"
#include "MapInterface.h"
#include "Quad2dInterface.h"
#include "Quad3dD.h"
#include "RenderObject.h"
#include "RenderPass.h"
#include "RenderTargetInterface.h"
#include "RenderingContextInterface.h"
#include "ShaderFactoryInterface.h"
#include "ShaderProgramInterface.h"
#include "TerrainHeightFieldBlitShaderInterface.h"
#include "TextureHolderInterface.h"
#include "TextureProjection.h"
#include "Vec2I.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {
std::string nextTargetName() {
    static std::atomic<uint64_t> nextId{0};
    return "terrain-height-field-" + std::to_string(nextId++);
}

// mercator tiles are warped into the equirectangular window by the subdivided quad
constexpr int32_t mercatorBlitSubdivisionFactor = 4;
// Keep selected DEM footprints inside the blend band and preserve their source detail.
constexpr double levelBlendBand = 0.15;
constexpr double maxSourceTexelFactor = 2.0;
constexpr size_t maxLevels = 12;
// render system extent: x (longitude) spans 2 pi, y (colatitude) spans pi
constexpr double worldWidth = 2.0 * M_PI;
constexpr double worldHeight = M_PI;
constexpr double worldMinX = -2.0 * M_PI;
constexpr double worldMaxY = 0.0;
constexpr double boundsEps = 1e-9;

bool debugEnabled() {
    static const bool enabled = [] {
        const char *value = std::getenv("OMM_TERRAIN_HEIGHT_FIELD_DEBUG");
        return value && std::string(value) == "1";
    }();
    return enabled;
}

const std::shared_ptr<TextureHolderInterface> &demTexture(const Tiled2dMapRasterTileInfo &tile) {
    return tile.elevationTextureHolder ? tile.elevationTextureHolder : tile.textureHolder;
}

struct RenderBounds {
    double west, east, north, south; // north > south in render system coordinates
    bool contains(const RenderBounds &other) const {
        return other.west >= west - boundsEps && other.east <= east + boundsEps && other.north <= north + boundsEps &&
               other.south >= south - boundsEps;
    }
    bool intersects(const RenderBounds &other) const {
        return other.west < east && other.east > west && other.south < north && other.north > south;
    }
};

RenderBounds renderBoundsOf(const ::RectCoord &bounds) {
    return {std::min(bounds.topLeft.x, bounds.bottomRight.x), std::max(bounds.topLeft.x, bounds.bottomRight.x),
            std::max(bounds.topLeft.y, bounds.bottomRight.y), std::min(bounds.topLeft.y, bounds.bottomRight.y)};
}

RenderBounds renderBoundsOf(const ::RectD &window) {
    return {window.x, window.x + window.width, window.y, window.y + window.height};
}

// Full rectangle-union coverage, rather than a bounding-box check: disconnected DEM tiles
// can surround a missing tile. Sweep x slabs and merge their covered y intervals.
bool coveredByTiles(const RenderBounds &query, const std::vector<RectD> &tiles) {
    std::vector<double> edges{query.west, query.east};
    for (const auto &tile : tiles) {
        const auto b = renderBoundsOf(tile);
        if (b.contains(query)) return true;
        if (!b.intersects(query)) continue;
        edges.push_back(std::clamp(b.west, query.west, query.east));
        edges.push_back(std::clamp(b.east, query.west, query.east));
    }
    std::sort(edges.begin(), edges.end());
    for (size_t i = 1; i < edges.size(); ++i) {
        if (edges[i] - edges[i - 1] <= boundsEps) continue;
        const double x = 0.5 * (edges[i] + edges[i - 1]);
        std::vector<std::pair<double, double>> intervals;
        for (const auto &tile : tiles) {
            const auto b = renderBoundsOf(tile);
            if (x >= b.west - boundsEps && x <= b.east + boundsEps) {
                intervals.emplace_back(b.south, b.north);
            }
        }
        std::sort(intervals.begin(), intervals.end());
        double coveredNorth = query.south;
        for (const auto &[south, north] : intervals) {
            if (south > coveredNorth + boundsEps) break;
            coveredNorth = std::max(coveredNorth, north);
        }
        if (coveredNorth < query.north - boundsEps) return false;
    }
    return true;
}

RenderBounds shiftedToWindow(RenderBounds bounds, const RenderBounds &window) {
    const double shift = std::round((0.5 * (window.west + window.east) -
                                     0.5 * (bounds.west + bounds.east)) / worldWidth) * worldWidth;
    bounds.west += shift;
    bounds.east += shift;
    return bounds;
}

// see TessellationSettings.h
constexpr double drapedMeshSegments = DRAPED_TILE_MESH_SEGMENTS;
constexpr double minDrapedMeshSpacing = DRAPED_TILE_MAX_CHORD_METERS / 6378137.0;
constexpr double drapedMeshSpacingFactor = DRAPED_TILE_CHORD_FACTOR;
} // namespace

int32_t TerrainHeightField::sizeFromEnvironment() {
    const char *value = std::getenv("OMM_TERRAIN_HEIGHT_FIELD_SIZE");
    const int32_t parsed = value ? std::atoi(value) : 0;
    return parsed >= 256 && parsed <= 8192 ? parsed : 1024;
}

TerrainHeightField::TerrainHeightField(const std::weak_ptr<MapInterface> &mapInterface,
                                       const std::shared_ptr<Tiled2dMapElevationProvider> &provider,
                                       int32_t demCoordinateSystemIdentifier, int32_t size)
    : mapInterface(mapInterface)
    , provider(provider)
    , demCoordinateSystemIdentifier(demCoordinateSystemIdentifier)
    , size(size)
    , targetName(nextTargetName()) {}

TerrainHeightField::~TerrainHeightField() = default;

void TerrainHeightField::onTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &tiles) {
    std::vector<Tiled2dMapRasterTileInfo> next;
    next.reserve(tiles.size());
    for (auto it = tiles.begin(); it != tiles.end(); ++it) {
        if (demTexture(*it)) {
            next.push_back(*it);
        }
    }
    std::lock_guard<std::mutex> lock(mutex);
    const bool unchanged = next.size() == pendingTiles.size() &&
                           std::equal(next.begin(), next.end(), pendingTiles.begin(), [](const auto &a, const auto &b) {
                               return a.tileInfo.tileInfo == b.tileInfo.tileInfo && demTexture(a) == demTexture(b);
                           });
    if (unchanged && receivedTileUpdate) {
        return;
    }
    receivedTileUpdate = true;
    pendingTiles = std::move(next);
    ++tilesRevision;
}

bool TerrainHeightField::ensureLevel(Level &level) {
    if (level.target && level.texture && level.shader) {
        return true;
    }
    const auto map = mapInterface.lock();
    const auto context = map ? map->getRenderingContext() : nullptr;
    const auto shaderFactory = map ? map->getShaderFactory() : nullptr;
    if (!context || !shaderFactory) {
        return false;
    }
    if (!level.shader) {
        level.shader = shaderFactory->createTerrainHeightFieldBlitShader();
        if (level.shader) {
            level.shader->setDecode(provider->getDecodeFactors(), provider->getDecodeBaseShift());
        }
    }
    if (level.shader && !level.target) {
        level.target = context->getCreateTerrainHeightFieldTarget(level.targetName, Vec2I(level.size, level.size));
        if (level.target) {
            level.target->setCached(true);
        }
    }
    if (level.target && !level.texture) {
        level.texture = level.target->getTexture(Vec2I(level.size, level.size));
    }
    if (!level.shader || !level.target || !level.texture) {
        // The backend cannot build the field; displaced tiles fall back to the sphere.
        std::lock_guard<std::mutex> lock(mutex);
        targetUnavailable = true;
        return false;
    }
    return true;
}

void TerrainHeightField::releaseLevel(Level &level) {
    for (auto &[info, entry] : level.blits) {
        entry.quad->asGraphicsObject()->clear();
    }
    level.blits.clear();
    level.pass = nullptr;
    if (level.target) {
        if (const auto map = mapInterface.lock()) {
            if (const auto context = map->getRenderingContext()) {
                context->deleteOffscreenRenderTarget(level.targetName);
            }
        }
    }
    level.target = nullptr;
    level.texture = nullptr;
    level.shader = nullptr;
}

std::vector<std::shared_ptr<RenderPassInterface>> TerrainHeightField::buildRenderPasses() {
    uint64_t revision;
    bool rebuild;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (targetUnavailable) {
            return {};
        }
        revision = tilesRevision;
        rebuild = revision != builtRevision;
    }
    // a revision only counts as built once its blits exist; otherwise the next frame retries it
    if (rebuild && rebuildBlits()) {
        std::lock_guard<std::mutex> lock(mutex);
        builtRevision = revision;
        if (!builtTileSet) referenceNotificationPending = true;
        builtTileSet = true;
    }
    std::function<void()> callback;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (referenceNotificationPending) callback = referenceChangedCallback;
        referenceNotificationPending = false;
    }
    if (callback) callback();
    // The retained targets stay valid while their tile set and windows are unchanged.
    // rebuildBlits() invalidates each rebuilt level; the target also tracks a lost backing texture.
    return renderPasses;
}

bool TerrainHeightField::rebuildBlits() {
    const auto map = mapInterface.lock();
    const auto context = map ? map->getRenderingContext() : nullptr;
    const auto graphicsFactory = map ? map->getGraphicsObjectFactory() : nullptr;
    const auto conversionHelper = map ? map->getCoordinateConverterHelper() : nullptr;
    if (!context || !graphicsFactory || !conversionHelper) {
        return false;
    }

    std::vector<Tiled2dMapRasterTileInfo> tiles;
    {
        std::lock_guard<std::mutex> lock(mutex);
        tiles = pendingTiles;
    }
    // coarse tiles first, so finer tiles overwrite them in the targets
    std::sort(tiles.begin(), tiles.end(), [](const auto &a, const auto &b) {
        const auto &ia = a.tileInfo.tileInfo;
        const auto &ib = b.tileInfo.tileInfo;
        return ia.zoomIdentifier != ib.zoomIdentifier ? ia.zoomIdentifier < ib.zoomIdentifier : ia < ib;
    });

    std::vector<RenderBounds> tileBounds;
    tileBounds.reserve(tiles.size());
    for (const auto &tile : tiles) {
        tileBounds.push_back(renderBoundsOf(conversionHelper->convertRectToRenderSystem(tile.tileInfo.tileInfo.bounds)));
    }

    // level windows: centered on the finest tiles, texel size doubling per level up to the world
    std::vector<RectD> windows;
    std::vector<int32_t> sizes;
    double nextFinestMeshSpacing = 0.0;
    if (!tiles.empty()) {
        const int32_t finestZoom = tiles.back().tileInfo.tileInfo.zoomIdentifier;
        const auto firstFinest = std::find_if(tiles.begin(), tiles.end(), [finestZoom](const auto &tile) {
            return tile.tileInfo.tileInfo.zoomIdentifier == finestZoom;
        });
        const size_t firstFinestIndex = static_cast<size_t>(firstFinest - tiles.begin());
        const double anchorX = 0.5 * (tileBounds[firstFinestIndex].west + tileBounds[firstFinestIndex].east);
        std::vector<RenderBounds> unwrappedBounds = tileBounds;
        for (auto &bounds : unwrappedBounds) {
            const double centerX = 0.5 * (bounds.west + bounds.east);
            const double offset = std::round((anchorX - centerX) / worldWidth) * worldWidth;
            bounds.west += offset;
            bounds.east += offset;
        }
        double finestTexel = 0.0;
        std::optional<RenderBounds> finestUnion;
        for (size_t i = 0; i < tiles.size(); ++i) {
            if (tiles[i].tileInfo.tileInfo.zoomIdentifier != finestZoom) {
                continue;
            }
            const auto texture = demTexture(tiles[i]);
            const int32_t textureWidth = std::max(1, texture->getTextureWidth());
            const double tileWidth = unwrappedBounds[i].east - unwrappedBounds[i].west;
            finestTexel = std::max(finestTexel, tileWidth / textureWidth);
            nextFinestMeshSpacing = std::max(nextFinestMeshSpacing, tileWidth / drapedMeshSegments);
            if (!finestUnion) {
                finestUnion = unwrappedBounds[i];
            } else {
                finestUnion->west = std::min(finestUnion->west, unwrappedBounds[i].west);
                finestUnion->east = std::max(finestUnion->east, unwrappedBounds[i].east);
                finestUnion->north = std::max(finestUnion->north, unwrappedBounds[i].north);
                finestUnion->south = std::min(finestUnion->south, unwrappedBounds[i].south);
            }
        }
        // the coarsest level only has to cover the loaded tiles, not the world
        RenderBounds loadedUnion = unwrappedBounds.front();
        for (const auto &b : unwrappedBounds) {
            loadedUnion.west = std::min(loadedUnion.west, b.west);
            loadedUnion.east = std::max(loadedUnion.east, b.east);
            loadedUnion.north = std::max(loadedUnion.north, b.north);
            loadedUnion.south = std::min(loadedUnion.south, b.south);
        }
        const double texel = std::max(finestTexel, 1e-9);
        // render y is the colatitude; a radian of longitude spans cos(latitude) of a radian of latitude
        // on the ground, so a window with the same angular extent in both axes has coarser texels
        // north-south than the (mercator, square on the ground) DEM tiles. Scale the height so the
        // texels are square on the ground.
        const double cosLatitude = std::max(0.2, -std::sin(0.5 * (finestUnion->north + finestUnion->south)));
        // Bound texture growth while retaining detail across the selected tile footprint.
        const int32_t maxLevelSize = std::min(8192, size * 2);
        for (size_t level = 0; level < maxLevels; ++level) {
            const double sourceTexel = texel * std::pow(2.0, static_cast<double>(level));
            RenderBounds required = *finestUnion;
            for (size_t i = 0; i < tiles.size(); ++i) {
                const auto &b = unwrappedBounds[i];
                const double tileTexel = (b.east - b.west) / std::max(1, demTexture(tiles[i])->getTextureWidth());
                if (tileTexel > sourceTexel * (1.0 + 1e-6) && level + 1 < maxLevels) continue;
                required.west = std::min(required.west, b.west);
                required.east = std::max(required.east, b.east);
                required.north = std::max(required.north, b.north);
                required.south = std::min(required.south, b.south);
            }
            const double centerX = 0.5 * (required.west + required.east);
            const double centerY = 0.5 * (required.north + required.south);
            const double interior = 1.0 - 2.0 * levelBlendBand;
            const double requiredExtent = std::max(required.east - required.west,
                                                   (required.north - required.south) / cosLatitude);
            const double fullExtent = std::max(sourceTexel * size, (requiredExtent + 4.0 * sourceTexel) / interior);
            const double extent = std::min(fullExtent, worldWidth);
            const double extentY = std::min(fullExtent * cosLatitude, worldHeight);
            int32_t levelSize = size;
            while (levelSize < maxLevelSize && extent / levelSize > maxSourceTexelFactor * sourceTexel) {
                levelSize = std::min(maxLevelSize, levelSize * 2);
            }
            const double levelTexel = extent / levelSize;
            const double levelTexelY = extentY / levelSize;
            // Center on the unwrapped tiles. A window may cross the longitude seam; blits copy
            // intersecting tiles into that period, and the sampling shaders wrap to the window.
            // Snap to the texel grid so a texel keeps its content as finest tiles move.
            double west = centerX - extent * 0.5;
            west = worldMinX + std::floor((west - worldMinX) / levelTexel) * levelTexel;
            double north = centerY + extentY * 0.5;
            north = std::min(worldMaxY, std::max(north, worldMaxY - worldHeight + extentY));
            north = worldMaxY - std::floor((worldMaxY - north) / levelTexelY) * levelTexelY;
            windows.emplace_back(west, north, extent, -extentY);
            sizes.push_back(levelSize);
            const bool coversLoaded = west <= loadedUnion.west && west + extent >= loadedUnion.east &&
                                      north >= loadedUnion.north && north - extentY <= loadedUnion.south;
            // stop once a level covers the loaded tiles or the world; the converted tile bounds carry
            // a relative error of about 1e-8, so the comparison needs a tolerance
            if (coversLoaded || (fullExtent >= worldWidth * (1.0 - 1e-6) && fullExtent * cosLatitude >= worldHeight * (1.0 - 1e-6))) {
                break;
            }
        }
    }

    const bool webMercator = demCoordinateSystemIdentifier == CoordinateSystemIdentifiers::EPSG3857();
    for (size_t l = levels.size(); l < windows.size(); ++l) {
        Level level;
        level.targetName = targetName + "-" + std::to_string(l);
        levels.push_back(std::move(level));
    }
    for (size_t l = windows.size(); l < levels.size(); ++l) {
        releaseLevel(levels[l]);
    }
    levels.resize(windows.size());

    renderPasses.clear();
    std::vector<std::shared_ptr<TextureHolderInterface>> levelTextures;
    std::vector<::RectD> levelWindows;
    std::vector<CoverageLevel> nextCoverageLevels;
    for (size_t l = 0; l < levels.size(); ++l) {
        auto &level = levels[l];
        if (level.size != sizes[l]) {
            // the level size changed (finer DEM or world clamp): recreate the target
            releaseLevel(level);
            level.size = sizes[l];
        }
        if (!ensureLevel(level)) {
            break;
        }
        level.window = windows[l];
        level.shader->setWindow(level.window);
        const auto levelBounds = renderBoundsOf(level.window);

        std::unordered_map<BlitKey, BlitEntry, BlitKeyHash> nextBlits;
        std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;
        std::vector<RectD> blittedBounds;
        const double levelTexel = level.window.width / std::max(1, level.size);
        for (size_t i = 0; i < tiles.size(); ++i) {
            const auto &tile = tiles[i];
            const auto &info = tile.tileInfo.tileInfo;
            const auto &baseBounds = tileBounds[i];
            // a tile that is smaller than half a texel of this level adds nothing to it
            const double widthInTexels = (baseBounds.east - baseBounds.west) / levelTexel;
            if (widthInTexels < 0.5) {
                continue;
            }
            // mercator warp segments proportional to the tile's size in texels: 2^4 for large tiles,
            // a single quad below 8 texels
            const int32_t subdivision =
                webMercator ? std::clamp(static_cast<int32_t>(std::ceil(std::log2(std::max(widthInTexels, 1.0)))) - 2, 0,
                                         mercatorBlitSubdivisionFactor)
                            : 0;
            // A level can straddle the longitude seam. Draw the copies that intersect its
            // unwrapped window; a world-sized parent tile may need two copies.
            const double levelCenterX = 0.5 * (levelBounds.west + levelBounds.east);
            const double tileCenterX = 0.5 * (baseBounds.west + baseBounds.east);
            const int32_t nearestOffset = static_cast<int32_t>(std::round((levelCenterX - tileCenterX) / worldWidth));
            for (int32_t offset = nearestOffset - 1; offset <= nearestOffset + 1; ++offset) {
                const double shift = static_cast<double>(offset) * worldWidth;
                const RenderBounds b{baseBounds.west + shift, baseBounds.east + shift, baseBounds.north, baseBounds.south};
                if (!levelBounds.intersects(b)) {
                    continue;
                }
                blittedBounds.emplace_back(b.west, b.north, b.east - b.west, b.south - b.north);
                const BlitKey key{info, offset};
                const auto texture = demTexture(tile);
                const auto existing = level.blits.find(key);
                if (existing != level.blits.end() && existing->second.texture == texture && existing->second.subdivision == subdivision) {
                    renderObjects.push_back(existing->second.renderObject);
                    nextBlits.emplace(key, existing->second);
                    continue;
                }
                const Quad3dD frame(Vec3D(b.west, b.north, 0.0), Vec3D(b.east, b.north, 0.0), Vec3D(b.east, b.south, 0.0),
                                    Vec3D(b.west, b.south, 0.0));
                auto quad = graphicsFactory->createQuad(level.shader->asShaderProgramInterface());
                quad->setTextureProjection(webMercator ? TextureProjection::WEB_MERCATOR : TextureProjection::LINEAR);
                quad->setSubdivisionFactor(subdivision);
                quad->setFrame(frame, RectD(0.0, 0.0, 1.0, 1.0), Vec3D(0.0, 0.0, 0.0), false);
                quad->asGraphicsObject()->setDebugLabel("TerrainHeightField L" + std::to_string(l) + " " +
                                                        std::to_string(info.zoomIdentifier) + "/" + std::to_string(info.x) + "/" +
                                                        std::to_string(info.y) + " offset " + std::to_string(offset));
                quad->loadTexture(context, texture);
                if (!quad->asGraphicsObject()->isReady()) {
                    quad->asGraphicsObject()->setup(context);
                }
                BlitEntry entry{texture, quad, std::make_shared<RenderObject>(quad->asGraphicsObject(), true), subdivision};
                renderObjects.push_back(entry.renderObject);
                nextBlits.emplace(key, std::move(entry));
            }
        }
        for (auto &[key, entry] : level.blits) {
            const auto replacement = nextBlits.find(key);
            if (replacement == nextBlits.end() || replacement->second.quad != entry.quad) {
                entry.quad->asGraphicsObject()->clear();
            }
        }
        level.blits = std::move(nextBlits);
        level.pass = std::make_shared<RenderPass>(
            RenderPassConfig(0, false, level.target, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
            renderObjects);
        renderPasses.push_back(level.pass);
        level.target->invalidate();

        levelTextures.push_back(level.texture);
        levelWindows.push_back(level.window);
        nextCoverageLevels.push_back({level.window, level.size, std::move(blittedBounds)});
        if (debugEnabled()) {
            fprintf(stderr, "TerrainHeightField level %zu size %d window %.6f,%.6f %.6f x %.6f blits %zu\n", l, level.size,
                    level.window.x, level.window.y, level.window.width, level.window.height, level.blits.size());
        }
    }

    const bool unsupported = !isSupported();
    if (unsupported) {
        // A later level can fail after earlier levels were prepared. Discard all of them so
        // sphere fallback has no stale field binding or partial offscreen passes.
        for (auto &level : levels) {
            releaseLevel(level);
        }
        levels.clear();
        renderPasses.clear();
        levelTextures.clear();
        levelWindows.clear();
        nextCoverageLevels.clear();
        nextFinestMeshSpacing = 0.0;
    }

    // the levels are bound globally; draped objects only carry an on/off flag and a height offset
    double maximumHeight = 0;
    const auto decode = provider->getDecodeFactors();
    const double encodingBound = std::abs(double(decode.x)) + std::abs(double(decode.y)) + std::abs(double(decode.z)) +
                                 std::abs(double(provider->getDecodeBaseShift()));
    for (const auto &tile : tiles) {
        const double bound = tile.cpuElevationGrid && tile.cpuElevationGrid->valid()
            ? tile.cpuElevationGrid->measuredAbsoluteHeightBound() : encodingBound;
        maximumHeight = std::isfinite(bound) ? std::max(maximumHeight, bound) : std::numeric_limits<double>::infinity();
    }
    // Cover RG16F quantization and float arithmetic in height-field filtering.
    const float paddedHeight = float(maximumHeight * 1.002 + 1.0 / 6378137.0);
    context->setTerrainHeightField(levelTextures, levelWindows, std::isfinite(paddedHeight) ? paddedHeight : -1.f);

    {
        std::lock_guard<std::mutex> lock(mutex);
        // Coverage can change without changing the finest DEM spacing. Existing consumers
        // must reconsider their displacement after every rebuilt selection.
        referenceNotificationPending = true;
        hasLevels = !levelTextures.empty();
        finestMeshSpacing = nextFinestMeshSpacing;
        coverageLevels = std::move(nextCoverageLevels);
    }
    return true;
}

bool TerrainHeightField::isDraped(const ::RectCoord &bounds) const {
    return isDraped(bounds, 0);
}

bool TerrainHeightField::hasCoverage(const ::RectCoord &bounds) const {
    return canDrape(bounds, std::nullopt);
}

bool TerrainHeightField::isDraped(const ::RectCoord &bounds, int32_t meshSegments) const {
    return canDrape(bounds, meshSegments);
}

bool TerrainHeightField::canDrape(const ::RectCoord &bounds, std::optional<int32_t> meshSegments) const {
    const auto map = mapInterface.lock();
    const auto conversionHelper = map ? map->getCoordinateConverterHelper() : nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (!hasLevels || !conversionHelper) {
        return false;
    }
    const auto converted = conversionHelper->convertRectToRenderSystem(bounds);
    auto renderBounds = renderBoundsOf(converted);
    // Longitude rectangles may explicitly cross the dateline. Preserve their eastward span
    // instead of turning a small seam-crossing consumer into almost the whole world.
    if (converted.topLeft.x > converted.bottomRight.x &&
        (bounds.topLeft.systemIdentifier == CoordinateSystemIdentifiers::EPSG4326() ||
         bounds.topLeft.systemIdentifier == CoordinateSystemIdentifiers::EPSG3857() ||
         bounds.topLeft.systemIdentifier == CoordinateSystemIdentifiers::UnitSphere())) {
        renderBounds.west = converted.topLeft.x;
        renderBounds.east = converted.bottomRight.x + worldWidth;
    }
    // Sampling skips uncovered levels and only blends covered samples. One fully
    // covered level is therefore sufficient; holes in another level must not
    // flatten the entire consumer while its DEM selection is changing.
    bool covered = false;
    for (const auto &level : coverageLevels) {
        const auto window = renderBoundsOf(level.window);
        const auto shifted = shiftedToWindow(renderBounds, window);
        if (!window.contains(shifted)) continue;
        // Include the linear-filter footprint of this fallback level. At the
        // texture boundary the sampler clamps to the window.
        const double padX = level.window.width / (2.0 * level.size);
        const double padY = -level.window.height / (2.0 * level.size);
        const RenderBounds footprint{std::max(window.west, shifted.west - padX),
                                     std::min(window.east, shifted.east + padX),
                                     std::min(window.north, shifted.north + padY),
                                     std::max(window.south, shifted.south - padY)};
        if (coveredByTiles(footprint, level.tiles)) {
            covered = true;
            break;
        }
    }
    if (!covered) return false;
    // Raster surfaces keep available elevation. Other consumers retain the chord guard
    // so their coarse meshes cannot cut through the finer terrain depth reference.
    if (!meshSegments) return true;
    const double width = renderBounds.east - renderBounds.west;
    const double finestWidth = finestMeshSpacing * drapedMeshSegments;
    const double overzoom = finestWidth > 0.0 ? std::clamp(std::round(std::log2(width / finestWidth)), 0.0, 4.0) : 0.0;
    const double effectiveSegments = *meshSegments > 0 ? *meshSegments : drapedMeshSegments * std::pow(2.0, overzoom);
    const double meshSpacing = width / effectiveSegments;
    return meshSpacing <= maxDrapedMeshSpacing();
}

double TerrainHeightField::maxDrapedMeshSpacing() const {
    return std::max(minDrapedMeshSpacing, finestMeshSpacing * drapedMeshSpacingFactor);
}

int32_t TerrainHeightField::fixedMeshSegmentsFor(const ::RectCoord &bounds, int32_t minSegments, int32_t maxSegments) const {
    // Without complete DEM coverage the tile stays on the sphere, where extra segments only cost.
    if (!hasCoverage(bounds)) {
        return minSegments;
    }
    const auto map = mapInterface.lock();
    const auto conversionHelper = map ? map->getCoordinateConverterHelper() : nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (!hasLevels || !conversionHelper || minSegments <= 0) {
        return minSegments;
    }
    const auto converted = conversionHelper->convertRectToRenderSystem(bounds);
    double width = std::abs(converted.bottomRight.x - converted.topLeft.x);
    if (converted.topLeft.x > converted.bottomRight.x) {
        // Dateline-crossing rectangles keep their eastward span, as in canDrape.
        width = converted.bottomRight.x + worldWidth - converted.topLeft.x;
    }
    if (width / minSegments <= maxDrapedMeshSpacing()) {
        return minSegments;
    }
    // A refined tile is far coarser than the DEM. Follow the finest level as closely as the cap allows:
    // a mesh just within the coarse limit still floats metres above a camera near the ground.
    const double target = finestMeshSpacing * drapedMeshSpacingFactor;
    int32_t segments = minSegments;
    while (segments < maxSegments && width / segments > target) {
        segments *= 2;
    }
    return std::min(segments, maxSegments);
}

std::optional<bool> TerrainHeightField::terrainDisplacementFor(const ::RectCoord &bounds) const {
    return terrainDisplacementFor(bounds, 0);
}

std::optional<bool> TerrainHeightField::terrainDisplacementFor(const ::RectCoord &bounds, int32_t meshSegments) const {
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (targetUnavailable) return false;
        if (!hasLevels) {
            if (builtTileSet && tilesRevision == builtRevision) return false;
            return std::nullopt;
        }
    }
    return isDraped(bounds, meshSegments);
}

std::optional<bool> TerrainHeightField::rasterDisplacementFor(const ::RectCoord &bounds) const {
    bool loading = false;
    {
        const auto map = mapInterface.lock();
        const auto conversionHelper = map ? map->getCoordinateConverterHelper() : nullptr;
        std::lock_guard<std::mutex> lock(mutex);
        if (targetUnavailable) return false;
        if (conversionHelper && !loadingTileBounds.empty()) {
            const auto query = renderBoundsOf(conversionHelper->convertRectToRenderSystem(bounds));
            for (const auto &tile : loadingTileBounds) {
                const auto tileBounds = renderBoundsOf(tile);
                if (tileBounds.intersects(shiftedToWindow(query, tileBounds))) {
                    loading = true;
                    break;
                }
            }
        }
        if (!hasLevels) {
            if (builtTileSet && tilesRevision == builtRevision && !loading) return false;
            return std::nullopt;
        }
    }
    if (hasCoverage(bounds)) return true;
    if (loading) return std::nullopt;
    return false;
}

void TerrainHeightField::setLoadingTiles(const std::vector<::RectCoord> &bounds) {
    const auto map = mapInterface.lock();
    const auto conversionHelper = map ? map->getCoordinateConverterHelper() : nullptr;
    if (!conversionHelper) return;
    std::vector<::RectD> converted;
    converted.reserve(bounds.size());
    for (const auto &rect : bounds) {
        const auto renderRect = conversionHelper->convertRectToRenderSystem(rect);
        const double west = std::min(renderRect.topLeft.x, renderRect.bottomRight.x);
        const double east = std::max(renderRect.topLeft.x, renderRect.bottomRight.x);
        const double north = std::max(renderRect.topLeft.y, renderRect.bottomRight.y);
        const double south = std::min(renderRect.topLeft.y, renderRect.bottomRight.y);
        converted.emplace_back(west, north, east - west, south - north);
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        const bool unchanged = converted.size() == loadingTileBounds.size() &&
            std::equal(converted.begin(), converted.end(), loadingTileBounds.begin(), [](const auto &a, const auto &b) {
                return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
            });
        if (unchanged) return;
        loadingTileBounds = std::move(converted);
        // Raster tiles waiting for these DEM tiles decide once they finish or are dropped.
        referenceNotificationPending = true;
    }
    map->invalidate();
}

bool TerrainHeightField::hasContent() const {
    std::lock_guard<std::mutex> lock(mutex);
    return hasLevels;
}

bool TerrainHeightField::isUpToDate() const {
    std::lock_guard<std::mutex> lock(mutex);
    return targetUnavailable || tilesRevision == builtRevision;
}

bool TerrainHeightField::isSupported() const {
    std::lock_guard<std::mutex> lock(mutex);
    return !targetUnavailable;
}

void TerrainHeightField::setReferenceChangedCallback(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(mutex);
    referenceChangedCallback = std::move(callback);
}

void TerrainHeightField::clear() {
    for (auto &level : levels) {
        releaseLevel(level);
    }
    levels.clear();
    renderPasses.clear();
    if (const auto map = mapInterface.lock()) {
        if (const auto context = map->getRenderingContext()) {
            context->setTerrainHeightField({}, {}, 0);
        }
    }
    std::lock_guard<std::mutex> lock(mutex);
    hasLevels = false;
    finestMeshSpacing = 0.0;
    coverageLevels.clear();
    builtTileSet = false;
    builtRevision = 0;
}

std::string TerrainHeightField::debugState() const {
    std::lock_guard<std::mutex> lock(mutex);
    return "tilesRevision=" + std::to_string(tilesRevision) + " builtRevision=" + std::to_string(builtRevision) +
           " pending=" + std::to_string(pendingTiles.size()) + " field=" + (hasLevels ? "yes" : "no");
}
