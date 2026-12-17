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
#include "RectD.h"
#include "RenderPassInterface.h"
#include "Tiled2dMapElevationProvider.h"
#include "Tiled2dMapRasterTileInfo.h"
#include "VectorSet.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class MapInterface;
class Quad2dInterface;
class RenderObjectInterface;
class RenderTargetInterface;
class TerrainHeightFieldBlitShaderInterface;
class TextureHolderInterface;

// Prototype of a shared GPU height field for terrain-draped rendering (see
// docs/terrain-height-field-evaluation.md).
//
// The currently loaded raster-dem tiles are blitted, coarse to fine, into a small pyramid of
// retained float render targets ("levels"). Every level is a window in render system
// coordinates centered on the finest DEM tiles; each coarser level doubles the texel size until
// the window covers the world. Draped objects bind the finest level that contains their bounds
// per vertex in the draped shaders, so the DEM pyramid and the data tiles need neither matching
// zoom levels nor per-tile pairing.
//
// Tile updates may arrive on any thread; targets, blit objects and render passes are built on the
// graphics thread in buildRenderPasses().
class TerrainHeightField : public std::enable_shared_from_this<TerrainHeightField> {
  public:
    // OMM_TERRAIN_HEIGHT_FIELD_SIZE overrides the base texel count per side (default 1024).
    // Targets may grow up to twice this size (maximum 8192) to retain selected DEM detail.
    static int32_t sizeFromEnvironment();

    TerrainHeightField(const std::weak_ptr<MapInterface> &mapInterface,
                       const std::shared_ptr<Tiled2dMapElevationProvider> &provider,
                       int32_t demCoordinateSystemIdentifier, int32_t size);
    ~TerrainHeightField();

    // Any thread. Replaces the DEM tile set that the next blit uses.
    void onTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &tiles);

    // Graphics thread. Creates the level targets on first use, rebuilds the blit objects when the
    // tile set changed and returns the passes drawing the levels. Invokes the reference callback
    // when any level's texture or window changed.
    std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses();

    // Whether a draped object with the given bounds follows the field. The levels are bound globally;
    // objects opt in with set_terrain_displacement. False before the levels exist, when unsupported,
    // when the sampling footprint has incomplete DEM coverage, and for tiles whose displaced mesh
    // would be far coarser than the finest DEM tiles (their chords would cut through the terrain;
    // they stay on the sphere).
    bool isDraped(const ::RectCoord &bounds) const;
    // Raster surfaces keep available terrain at coarse tile levels. Requires complete DEM
    // sampling coverage, without rejecting the consumer's mesh against the finest DEM tile.
    bool hasCoverage(const ::RectCoord &bounds) const;
    // For consumers with a fixed mesh, use its actual segments per tile edge instead of the
    // overzoom patch-grid estimate used by terrain-aware vector raster tiles.
    bool isDraped(const ::RectCoord &bounds, int32_t meshSegments) const;
    // Segments per tile edge for a fixed mesh: minSegments when isDraped accepts that mesh or the DEM
    // does not cover the tile, otherwise the power-of-two multiple whose chords match the finest DEM level, capped at maxSegments. Coarse
    // tiles, for example of a source whose finest level is far below the DEM, would otherwise stay on
    // the sphere.
    int32_t fixedMeshSegmentsFor(const ::RectCoord &bounds, int32_t minSegments, int32_t maxSegments) const;

    // Undecided while the field is still being built; false when the backend cannot build it,
    // so displaced tiles can finish on the sphere. A built empty DEM selection resolves false;
    // before the first DEM update the decision remains pending.
    std::optional<bool> terrainDisplacementFor(const ::RectCoord &bounds) const;
    std::optional<bool> terrainDisplacementFor(const ::RectCoord &bounds, int32_t meshSegments) const;

    // Drape decision of a raster surface: covered by the field. Raster tiles are the terrain surface, so
    // no mesh density check applies. Undecided (nullopt) while the field is pending, and while the DEM
    // tile that would cover an uncovered tile is still loading (see setLoadingTiles); false once no DEM
    // is expected there.
    std::optional<bool> rasterDisplacementFor(const ::RectCoord &bounds) const;

    // Bounds of the DEM tiles the elevation source selected but has not loaded yet (DEM source thread).
    void setLoadingTiles(const std::vector<::RectCoord> &bounds);

    // True once at least one level has been built.
    bool hasContent() const;

    // True when the blit objects reflect the current tile set. The levels themselves are drawn
    // in the offscreen pass of the next frame.
    bool isUpToDate() const;

    // False once the backend reported that it has no float render target.
    bool isSupported() const;

    // Called on the graphics thread whenever the references changed.
    void setReferenceChangedCallback(std::function<void()> callback);

    // Graphics thread. Releases the targets and the blit objects.
    void clear();

    std::string debugState() const;

  private:
    struct BlitKey {
        Tiled2dMapTileInfo tile;
        int32_t worldOffset;

        bool operator==(const BlitKey &other) const { return tile == other.tile && worldOffset == other.worldOffset; }
    };
    struct BlitKeyHash {
        size_t operator()(const BlitKey &key) const {
            return std::hash<Tiled2dMapTileInfo>{}(key.tile) ^ (std::hash<int32_t>{}(key.worldOffset) << 1);
        }
    };
    struct BlitEntry {
        std::shared_ptr<TextureHolderInterface> texture;
        std::shared_ptr<Quad2dInterface> quad;
        std::shared_ptr<RenderObjectInterface> renderObject;
        int32_t subdivision = 0;
    };
    struct Level {
        std::string targetName;
        int32_t size = 0; // texels per side
        std::shared_ptr<RenderTargetInterface> target;
        std::shared_ptr<TextureHolderInterface> texture;
        std::shared_ptr<TerrainHeightFieldBlitShaderInterface> shader;
        std::unordered_map<BlitKey, BlitEntry, BlitKeyHash> blits;
        std::shared_ptr<RenderPassInterface> pass;
        ::RectD window = ::RectD(0.0, 0.0, 0.0, 0.0); // render system coordinates
    };

    struct CoverageLevel {
        ::RectD window;
        int32_t size;
        std::vector<::RectD> tiles;
    };

    bool canDrape(const ::RectCoord &bounds, std::optional<int32_t> meshSegments) const;
    // Largest chord of a draped mesh that still follows the finest DEM level. Requires the mutex.
    double maxDrapedMeshSpacing() const;
    bool ensureLevel(Level &level);
    void releaseLevel(Level &level);
    // false if the map's rendering dependencies are unavailable and nothing was built
    bool rebuildBlits();

    const std::weak_ptr<MapInterface> mapInterface;
    const std::shared_ptr<Tiled2dMapElevationProvider> provider;
    const int32_t demCoordinateSystemIdentifier;
    const int32_t size;
    const std::string targetName;

    mutable std::mutex mutex;
    // render system bounds of DEM tiles still loading, see setLoadingTiles
    std::vector<::RectD> loadingTileBounds;
    std::vector<Tiled2dMapRasterTileInfo> pendingTiles;
    uint64_t tilesRevision = 0;
    uint64_t builtRevision = 0;
    bool receivedTileUpdate = false;
    bool builtTileSet = false;
    bool referenceNotificationPending = false;
    std::vector<CoverageLevel> coverageLevels; // built blit footprints, protected by mutex
    bool targetUnavailable = false;
    bool hasLevels = false;
    double finestMeshSpacing = 0.0; // render units, see isDraped
    std::function<void()> referenceChangedCallback;

    // graphics thread only
    std::vector<Level> levels; // finest level first
    std::vector<std::shared_ptr<RenderPassInterface>> renderPasses;
};
