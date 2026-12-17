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

#include <atomic>
#include "TileGeometryCache.h"

#include "Tiled2dMapVectorSourceDataManager.h"
#include "SpriteData.h"

class Tiled2dMapVectorLayer;

class Tiled2dMapVectorTile;

class Tiled2dMapVectorSourceTileDataManager : public Tiled2dMapVectorLayerTileCallbackInterface,
                                              public Tiled2dMapVectorSourceDataManager,
                                              public std::enable_shared_from_this<Tiled2dMapVectorSourceTileDataManager> {
public:
    using Tiled2dMapVectorSourceDataManager::Tiled2dMapVectorSourceDataManager;

    virtual bool update();

    bool hasPendingRenderPasses() const { return renderPassesDirty.load(); }

    void flushRenderPasses();

    virtual void pause() override;

    virtual void resume() override;

    virtual void setup() override;

    virtual void clear() override;

    virtual void setAlpha(float alpha) override;

    virtual void tileIsReady(const Tiled2dMapVersionedTileInfo &tile,
                             const std::string &layerIdentifier,
                             const WeakActor<Tiled2dMapVectorTile> &tileActor) override;

    void tileIsInteractable(const std::string &layerIdentifier) override;

    virtual void setSelectionDelegate(const std::weak_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> &selectionDelegate) override;

    void updateMaskObjects();

    bool onClickUnconfirmed(const std::string &layer, const Vec2F &posScreen) override;

    bool onClickConfirmed(const std::string &layer, const Vec2F &posScreen) override;

    bool onDoubleClick(const std::string &layer, const Vec2F &posScreen) override;

    bool onLongPress(const std::string &layer, const Vec2F &posScreen) override;

    bool onTwoFingerClick(const std::string &layer, const Vec2F &posScreen1, const Vec2F &posScreen2) override;

    void clearTouch() override;

    bool performClick(const std::string &layer, const Coord &coord) override;

    void setSprites(std::string spriteId, std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture) override;

    // the terrain height field gained content or changed its finest resolution
    virtual void onTerrainDisplacementChanged();

    virtual void reloadLayerContent(const std::vector<std::tuple<std::shared_ptr<VectorLayerDescription>, int32_t>> &descriptionLayerIndexPairs) = 0;

protected:
    struct TileRenderObjectGroup {
        int32_t layerIndex;
        int32_t renderIndex;
        std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;
        // Captured with the graphics objects so replacement geometry cannot change their coverage check.
        std::optional<int32_t> meshSegments = std::nullopt;
        bool translucentFill = false;
        // Drape decision of a raster tile for the captured mesh, see Tiled2dMapVectorRasterTile::getReportedTerrainDisplacement.
        std::optional<bool> terrainDisplaced = std::nullopt;
    };

    Actor<Tiled2dMapVectorTile> createTileActor(const Tiled2dMapVersionedTileInfo &tileInfo,
                                                const std::shared_ptr<VectorLayerDescription> &layerDescription);

    // nullopt while the height field is pending, false when unsupported or too coarse
    std::optional<bool> terrainDisplacementFor(const ::RectCoord &bounds, int32_t meshSegments) const;
    // Whether a sub tile with terrain geometry is drawn: covered and draped by the height field.
    bool drawsDisplaced(const ::RectCoord &bounds, const TileRenderObjectGroup &group) const;
    virtual int maskSubdivisionFactorFor(const Tiled2dMapTileInfo &tile) const;
    bool terrainMasksNeedUpdate();
    void applyTerrainDisplacementToMask(const Tiled2dMapVersionedTileInfo &tileInfo, const Tiled2dMapLayerMaskWrapper &wrapper);

    void setupExistingTilesWithSprite(const std::string &spriteId, const std::shared_ptr<SpriteData> &spriteData,
                                      const std::shared_ptr<TextureHolderInterface> &spriteTexture);

    virtual void pregenerateRenderPasses();

    virtual void onTileCompletelyReady(const Tiled2dMapVersionedTileInfo &tileInfo) = 0;

    void finishTileSetup(const Tiled2dMapVersionedTileInfo &tileInfo);

    std::unordered_map<Tiled2dMapVersionedTileInfo, std::vector<TileRenderObjectGroup>> tileRenderObjectsMap;
    std::unordered_map<Tiled2dMapVersionedTileInfo, std::vector<std::tuple<int32_t, std::string, Actor<Tiled2dMapVectorTile>>>> tiles;
    std::unordered_map<Tiled2dMapVersionedTileInfo, Tiled2dMapLayerMaskWrapper> tileMaskMap;
    std::unordered_map<Tiled2dMapVersionedTileInfo, std::shared_ptr<TileGeometryCache>> geometryCaches;
    std::unordered_map<Tiled2dMapVersionedTileInfo, TileState> tileStateMap;
    std::unordered_set<Tiled2dMapVersionedTileInfo> tilesReady;
    std::unordered_map<Tiled2dMapVersionedTileInfo, std::unordered_set<int32_t>> tilesReadyControlSet;

    std::atomic_flag noPendingUpdateMasks = ATOMIC_FLAG_INIT;
    std::atomic_flag updateFlag = ATOMIC_FLAG_INIT;
    std::recursive_mutex updateMutex;
    std::unordered_map<Tiled2dMapVersionedTileInfo, Tiled2dMapLayerMaskWrapper> tileMasksToSetup;
    std::unordered_set<Tiled2dMapVersionedTileInfo> tilesToRemove;
    std::unordered_map<Tiled2dMapVersionedTileInfo, TileState> tileStateUpdates;

    std::unordered_set<std::string> interactableLayers;

    std::unordered_map<std::string, std::pair<std::shared_ptr<SpriteData>, std::shared_ptr<TextureHolderInterface>>> sprites;
    std::shared_ptr<SpriteData> spriteData;
    std::shared_ptr<TextureHolderInterface> spriteTexture;

    float alpha = 1.0;

private:
    void invalidateRenderPasses();

    std::atomic_bool renderPassesDirty = false;
};
