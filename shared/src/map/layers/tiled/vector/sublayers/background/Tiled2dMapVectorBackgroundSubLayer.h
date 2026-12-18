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

#include "Tiled2dMapVectorSubLayer.h"
#include "BackgroundVectorLayerDescription.h"
#include "ColorShaderInterface.h"
#include "RenderObject.h"
#include "Tiled2dMapVectorTileInfo.h"
#include "PolygonPatternGroupShaderInterface.h"
#include "SpriteData.h"
#include "TextureHolderInterface.h"
#include "PolygonGroup2dLayerObject.h"
#include "PolygonPatternGroup2dLayerObject.h"
#include "BackgroundGridObject.h"
#include "Tiled2dMapRasterTileInfo.h"
#include "VectorSet.h"
#include <functional>

class Tiled2dMapElevationProvider;

class TerrainHeightField;

class Tiled2dMapVectorBackgroundSubLayer : public Tiled2dMapVectorSubLayer, public std::enable_shared_from_this<Tiled2dMapVectorBackgroundSubLayer> {
public:
    Tiled2dMapVectorBackgroundSubLayer(const std::shared_ptr<BackgroundVectorLayerDescription> &description,
                                       const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                       const std::shared_ptr<Tiled2dMapElevationProvider> &elevationProvider = nullptr,
                                       const std::shared_ptr<TerrainHeightField> &heightField = nullptr)
        : description(description), featureStateManager(featureStateManager), elevationProvider(elevationProvider), heightField(heightField) {};

    ~Tiled2dMapVectorBackgroundSubLayer() {}

    virtual void update() override;

    virtual void onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t layerIndex) override;

    virtual void onRemoved() override;

    virtual void pause() override;

    virtual void resume() override;

    virtual void hide() override;

    virtual void show() override;

    virtual void setAlpha(float alpha) override;
    
    virtual std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses() override;

    virtual std::vector<std::shared_ptr<RenderPassInterface>> buildRenderPasses(const std::unordered_set<Tiled2dMapTileInfo> &tiles) override;

    virtual void updateTileData(const Tiled2dMapTileInfo &tileInfo, const std::shared_ptr<MaskingObjectInterface> &tileMask,
                                const std::vector<Tiled2dMapVectorTileInfo::FeatureTuple> &layerFeatures) override {};

    void updateTileMask(const Tiled2dMapTileInfo &tileInfo, const std::shared_ptr<MaskingObjectInterface> &tileMask) override {};

    virtual void clearTileData(const Tiled2dMapTileInfo &tileInfo) override {};

    virtual std::string getLayerDescriptionIdentifier() override;

    void setSprites(std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture);

    // Terrain-following background (3d with an elevation provider): one opaque tile in the
    // background colour per loaded DEM tile, displaced like a raster tile and drawn below all
    // other style layers. It closes the terrain surface before the draped raster layers arrive
    // (nothing shows through mountains) and keeps writing depth where they are missing.
    void onElevationTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &tiles);
    // The elevation references changed (height field appeared or moved): rebind the tiles.
    void onElevationReferenceChanged();
    void setTerrain(const std::shared_ptr<Tiled2dMapElevationProvider> &provider,
                    const std::shared_ptr<TerrainHeightField> &field);
    // Invoked on the graphics thread after the terrain tiles changed; the owner regenerates
    // its render passes.
    void setRenderPassesChangedCallback(std::function<void()> callback);
    // False while a terrain tile update is pending on the graphics thread.
    bool isTerrainBackgroundUpToDate() const;
    // True once onAdded created the displaced colour shader (3d with terrain, backend support).
    bool hasTerrainBackground() const;

private:
    // Base density is 2^5 segments. Coarser tiles gain one subdivision level
    // per DEM overzoom, up to 2^9 segments across the whole tile.
    const static int32_t TERRAIN_SUBDIVISION_FACTOR = 5;
    struct TerrainTile {
        std::shared_ptr<Textured2dLayerObject> object;
        std::shared_ptr<RenderObjectInterface> renderObject;
        int32_t segments = 1 << TERRAIN_SUBDIVISION_FACTOR;
    };

    void scheduleTerrainUpdate();
    void updateTerrainTiles(); // graphics thread
    // returns whether the tile follows the height field (rather than a per-tile DEM texture)
    bool applyTerrainElevation(const Tiled2dMapTileInfo &tileInfo, const TerrainTile &tile,
                               const std::shared_ptr<RenderingContextInterface> &renderingContext);
    void rebuildRenderPasses(); // locks mutex; callers may already hold it
    const static int32_t SUBDIVISION_FACTOR_3D_DEFAULT = 4;

    std::shared_ptr<BackgroundVectorLayerDescription> description;

    double dpFactor = 1.0;

    std::vector<std::shared_ptr<RenderPassInterface>> renderPasses;

    std::string patternName;
    std::shared_ptr<PolygonPatternGroup2dLayerObject> patternObject;
    std::shared_ptr<PolygonGroup2dLayerObject> polygonObject;
    // only set when the style asks for a grid through background-grid-color
    std::shared_ptr<BackgroundGridObject> gridObject;

    const std::shared_ptr<Tiled2dMapVectorStateManager> featureStateManager;
    std::shared_ptr<Tiled2dMapElevationProvider> elevationProvider;
    std::shared_ptr<TerrainHeightField> heightField;

    bool is3d = false;
    // background colour and pattern first, the terrain tiles, then the grid
    std::vector<std::shared_ptr<::RenderObjectInterface>> frontRenderObjects;
    std::shared_ptr<::RenderObjectInterface> gridRenderObject;
    std::shared_ptr<ColorShaderInterface> terrainShader;
    std::unordered_map<Tiled2dMapTileInfo, TerrainTile> terrainTiles;
    std::vector<Tiled2dMapRasterTileInfo> pendingTerrainTiles;
    uint64_t terrainRevision = 0;
    uint64_t terrainBuiltRevision = 0;
    std::function<void()> renderPassesChangedCallback;

    mutable std::recursive_mutex mutex;

    std::shared_ptr<SpriteData> spriteData;
    std::shared_ptr<TextureHolderInterface> spriteTexture;
};
