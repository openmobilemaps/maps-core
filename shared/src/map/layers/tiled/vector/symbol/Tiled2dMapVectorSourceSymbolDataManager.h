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
#include "Tiled2dMapVectorSourceTileDataManager.h"
#include "Tiled2dMapVectorSource.h"
#include "Tiled2dMapVectorSourceDataManager.h"
#include "SymbolVectorLayerDescription.h"
#include "TextHelper.h"
#include "SpriteData.h"
#include "FontLoaderResult.h"
#include "Tiled2dMapVectorSymbolGroup.h"
#include "TextInstancedInterface.h"
#include "FontProvider.h"
#include "CollisionGrid.h"
#include "SymbolAnimationCoordinator.h"
#include "SymbolAnimationCoordinatorMap.h"
#include "FontProviderManager.h"
#include "Tiled2dMapVectorLayerSymbolDelegateInterface.h"
#include "Tiled2dMapVectorSymbolState.h"
#include "MapPitchedLabelProjection.h"
#include "TerrainElevationAccess.h"
#include <functional>
#include <optional>

#ifdef OPENMOBILEMAPS_GL
#include "TextInstancedShaderOpenGl.h"
#endif

struct SymbolLayerReload {
    std::string sourceLayer;
    std::string layerIdentifier;
    bool rebuildRetained = false;
};

struct SymbolGroupReadiness {
    void addPendingGroups(size_t count) {
        pendingGroups += count;
        graphicsReady = false;
    }

    bool finishInitializingGroup() {
        return --pendingGroups == 0;
    }

    bool isInitialized() const { return pendingGroups == 0; }

    bool graphicsReady = false;
    bool displayed = false;
    bool selected = false;
    bool needsPlacementUpload = false;
private:
    size_t pendingGroups = 0;
};

class Tiled2dMapVectorSourceSymbolDataManager:
        public Tiled2dMapVectorSourceDataManager,
        public std::enable_shared_from_this<Tiled2dMapVectorSourceSymbolDataManager> {
public:
    Tiled2dMapVectorSourceSymbolDataManager(const WeakActor<Tiled2dMapVectorLayer> &vectorLayer,
                                            const std::shared_ptr<VectorMapDescription> &mapDescription,
                                            const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                            const std::string &source,
                                            const Actor<FontProviderManager> &fontProviderManager,
                                            const WeakActor<Tiled2dMapVectorSource> &vectorSource,
                                            const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                            const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate);

    void onAdded(const std::weak_ptr<::MapInterface> &mapInterface) override;

    void onRemoved() override;

    virtual void pause() override;

    virtual void resume() override;

    virtual void setup() override;

    virtual void clear() override;

    virtual void setAlpha(float alpha) override;

    void onVectorTilesUpdated(const std::string &sourceName, VectorSet<Tiled2dMapVectorTileInfo> currentTileInfos) override;

    void updateLayerDescriptions(std::vector<Tiled2dMapVectorLayerUpdateInformation> layerUpdates) override;

    void updateLayerDescription(std::shared_ptr<VectorLayerDescription> layerDescription,
                                int32_t legacyIndex,
                                bool needsTileReplace) override;

    void reloadLayerContent(const std::vector<SymbolLayerReload> &layers);

    // Cheaper than reloadLayerContent: re-evaluates style properties (e.g. icon/text-opacity) on
    // already-built symbol groups for the given layers, without touching tile content. Use when
    // only paint values could have changed, not which features are rendered.
    void refreshLayerStyle(const std::vector<std::string> &layerIdentifiers);

    void collisionDetection(std::vector<std::string> layerIdentifiers, std::shared_ptr<CollisionGrid> collisionGrid);

    bool update(int64_t now, bool updateTiles = true);
    bool hasPendingSymbolTileHandoff() const { return symbolTilesDirty || symbolHandoffPending; }
    bool prepareSymbolTileHandoff();
    void publishSymbolTileHandoff();

    void onFeatureStateChanged(uint64_t identifier,
        const std::shared_ptr<Tiled2dMapVectorStateManager> &previous,
        const std::shared_ptr<Tiled2dMapVectorStateManager> &requested);

    std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>> getSymbolsForState(
        const std::string &layerIdentifier, uint64_t featureIdentifier, bool visibleOnly,
        const std::optional<Tiled2dMapVersionedTileInfo> &tile = std::nullopt);

    std::vector<std::pair<Tiled2dMapVersionedTileInfo, Tiled2dMapVectorTileInfo::FeatureTuple>> getStateFeatures(
        const SymbolVectorLayerDescription &style, std::optional<uint64_t> identifier);

    void setSprites(std::string spriteId, std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture) override;

    bool onClickUnconfirmed(const std::string &layer, const Vec2F &posScreen) override;

    bool onClickConfirmed(const std::string &layer, const Vec2F &posScreen) override;

    bool onDoubleClick(const std::string &layer, const Vec2F &posScreen) override;

    bool onLongPress(const std::string &layer, const Vec2F &posScreen) override;

    bool onTwoFingerClick(const std::string &layer, const Vec2F &posScreen1, const Vec2F &posScreen2) override;

    void clearTouch() override;

    bool performClick(const std::string &layer, const Coord &coord) override;

    void onSymbolGroupInitialized(bool success, const Tiled2dMapVersionedTileInfo &tileInfo, const std::string &layerIdentifier, const WeakActor<Tiled2dMapVectorSymbolGroup> &symbolGroup);

    void onElevationTilesUpdated();

    void setElevationProvider(const std::shared_ptr<Tiled2dMapElevationProvider> &elevationProvider) override;

    void setSymbolDelegate(const /*not-null*/ std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> & symbolDelegate);

    void enableAnimations(bool enabled);

    LayerReadyState isReadyToRenderOffscreen() override;

private:
    friend struct SymbolTileHandoffTest;

    void captureSymbolStates(std::optional<uint64_t> identifier,
                            const std::shared_ptr<Tiled2dMapVectorStateManager> &previous = nullptr);
    bool updateSymbolStates(int64_t now);
    bool hasPendingSymbolStates() const;
    void forEachSymbolGroup(const std::function<void(const Actor<Tiled2dMapVectorSymbolGroup> &)> &visit);
    std::vector<std::shared_ptr<Tiled2dMapVectorSymbolState>> symbolStates;
    bool symbolStatesDirty = true;
    bool symbolStateRenderPassesDirty = false;
    int32_t lastSymbolStateId = -1;
    std::optional<double> lastSymbolStateZoom;
    bool animationsEnabled = true;
    std::unordered_map<std::string, std::vector<std::shared_ptr<Tiled2dMapVectorSymbolObject>>> retainedSymbols;
    std::unordered_map<std::string, std::vector<Actor<Tiled2dMapVectorSymbolGroup>>> retainedSymbolGroups;
    std::vector<Actor<Tiled2dMapVectorSymbolGroup>>
    createSymbolGroups(const Tiled2dMapVersionedTileInfo &tileInfo, const std::string &layerIdentifier,
                       std::shared_ptr<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>> features);

    void setupSymbolGroups(const Tiled2dMapVersionedTileInfo &tileInfo, const std::string &layerIdentifier);

    void refreshTerrainReaderForRevision(uint64_t revision);
    bool applyElevationToTile(const Tiled2dMapVersionedTileInfo &tileInfo, uint64_t revision);

    void invalidateSymbolTiles();
    void selectSymbolGroups();

    void setupExistingSymbolWithSprite(std::shared_ptr<SpriteData> spriteData, std::shared_ptr<TextureHolderInterface> spriteTexture);

    void pregenerateRenderPasses();

    const WeakActor<Tiled2dMapVectorSource> vectorSource;

    struct SymbolTile {
        // The source uses this object's address as the tile version. Keep it alive through handoff.
        Tiled2dMapVectorTileInfo::FeatureMap features;
        std::unordered_map<std::string, std::tuple<SymbolGroupReadiness, std::vector<Actor<Tiled2dMapVectorSymbolGroup>>>> layers;
    };
    void buildSymbolLayer(const Tiled2dMapVersionedTileInfo &tile, SymbolTile &symbols,
                          const std::string &sourceLayer, const std::string &identifier);
    std::unordered_map<Tiled2dMapVersionedTileInfo, SymbolTile> tileSymbolGroupMap;
    std::unordered_map<Tiled2dMapVersionedTileInfo, TileState> requestedTileStates;
    // The reader holds the provider, not a snapshot of its DEM tiles. A provider revision
    // change can alter a symbol's height even while the camera and vector tile stay fixed.
    std::shared_ptr<TerrainElevationReader> terrainElevationReader;
    std::optional<uint64_t> terrainReaderRevision;
    std::unordered_map<Tiled2dMapVersionedTileInfo, uint64_t> appliedTerrainRevisions;

    std::atomic_flag updateFlag = ATOMIC_FLAG_INIT;
    std::recursive_mutex updateMutex;
    std::vector<Actor<Tiled2dMapVectorSymbolGroup>> tilesToClear;
    bool symbolTilesDirty = false;
    bool symbolHandoffPending = false;

    std::unordered_map<std::string, std::shared_ptr<SymbolVectorLayerDescription>> layerDescriptions;

    TextHelper textHelper;
    Actor<FontProviderManager> fontProviderManager;

    std::vector<std::pair<std::shared_ptr<SpriteData>, std::shared_ptr<::TextureHolderInterface>>> sprites;

    float alpha = 1.0;

    std::unordered_set<std::string> interactableLayers;

    std::shared_ptr<SymbolAnimationCoordinatorMap> animationCoordinatorMap;
    std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> symbolDelegate;
    bool receivedTileUpdate = false;

#ifdef OPENMOBILEMAPS_GL
    // Higher counts can't be handled due to the limited UBO size
#include "TextInstancedShaderOpenGl.h"
    int32_t maxNumFeaturesPerGroup = TextInstancedShaderOpenGl::MAX_NUM_TEXT_STYLES;
#else
    // Glyph style indices reserve bit 15 for map-plane projection.
    int32_t maxNumFeaturesPerGroup = MapPitchedLabelProjection::styleIndexFlag;
#endif
};
