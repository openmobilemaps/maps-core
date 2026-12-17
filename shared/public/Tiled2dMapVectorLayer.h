#include "RasterRenderingInterface.h"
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
#include <variant>
#include "Actor.h"
#include "FontLoaderInterface.h"
#include "SpriteData.h"
#include "StringInterner.h"
#include "Tiled2dMapLayer.h"
#include "Tiled2dMapElevationProvider.h"
#include "TerrainHeightField.h"
#include "Tiled2dMapRasterSource.h"
#include "Tiled2dMapRasterSourceListener.h"
#include "Tiled2dMapVectorLayerConfig.h"
#include "Tiled2dMapVectorLayerInterface.h"
#include "Tiled2dMapVectorLayerLocalDataProviderInterface.h"
#include "Tiled2dMapVectorSource.h"
#include "Tiled2dMapVectorSourceListener.h"
#include "Tiled2dMapVectorStateManager.h"
#include "TiledLayerError.h"
#include "RenderPassConfig.h"
#include "RenderPassStencilOptions.h"
#include "Tiled2dMapTileInfo.h"
#include "Tiled2dMapVersionedTileInfo.h"
#include "Tiled2dMapZoomInfoOverrides.h"
#include "VectorLayerDescription.h"
#include "VectorMapSourceDescription.h"
#include "VectorSet.h"
#include <deque>
#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>

struct Tiled2dMapVectorLayerParserResult;
class RenderPass;
class Tiled2dMapVectorBackgroundSubLayer;
class MapTerrain;
class Tiled2dMapVectorSourceTileDataManager;
class FontProviderManager;
class Tiled2dMapVectorSourceRasterTileDataManager;
class Tiled2dMapVectorSourceVectorTileDataManager;
class Tiled2dMapVectorSourceSymbolDataManager;
class Tiled2dMapVectorSourceSymbolCollisionManager;
class Tiled2dMapVectorInteractionManager;

struct Tiled2dMapVectorLayerUpdateInformation {
    std::shared_ptr<VectorLayerDescription> layerDescription;
    std::shared_ptr<VectorLayerDescription> oldLayerDescription;
    int32_t legacyIndex;
    bool needsTileReplace;
};

enum class StateType : int {
    FEATURE = 0,
    GLOBAL = 1,
    BOTH = 2,
};

class Tiled2dMapVectorLayer : public Tiled2dMapLayer,
                              public TouchInterface,
                              public Tiled2dMapVectorLayerInterface,
                              public ActorObject,
                              public Tiled2dMapRasterSourceListener,
                              public Tiled2dMapVectorSourceListener {
  public:
    Tiled2dMapVectorLayer(const std::string &layerName, const std::optional<std::string> &remoteStyleJsonUrl,
                          const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                          const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                          const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides = std::nullopt,
                          const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate = nullptr,
                          const std::unordered_map<std::string, std::string> &sourceUrlParams = {},
                          const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider = nullptr);

    Tiled2dMapVectorLayer(const std::string &layerName, const std::optional<std::string> &remoteStyleJsonUrl,
                          const std::optional<std::string> &fallbackStyleJsonString,
                          const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                          const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                          const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides = std::nullopt,
                          const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate = nullptr,
                          const std::unordered_map<std::string, std::string> &sourceUrlParams = {},
                          const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider = nullptr);

    Tiled2dMapVectorLayer(const std::string &layerName,
                          const std::shared_ptr<VectorMapDescription> & mapDescription,
                          const std::shared_ptr<StringInterner> &stringTable,
                          const std::vector<std::shared_ptr<::LoaderInterface>> & loaders,
                          const std::shared_ptr<::FontLoaderInterface> & fontLoader,
                          const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides = std::nullopt,
                          const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate = nullptr,
                          const std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> &localDataProvider = nullptr,
                          const std::unordered_map<std::string, std::string> &sourceUrlParams = {});

    Tiled2dMapVectorLayer(const std::string &layerName, const std::vector<std::shared_ptr<::LoaderInterface>> &loaders,
                          const std::shared_ptr<::FontLoaderInterface> &fontLoader,
                          const std::optional<Tiled2dMapZoomInfoOverrides> &zoomInfoOverrides = std::nullopt,
                          const std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> &symbolDelegate = nullptr,
                          const std::unordered_map<std::string, std::string> &sourceUrlParams = {});

    virtual std::shared_ptr<::LayerInterface> asLayerInterface() override;

    virtual void update() override;

    virtual std::vector<std::shared_ptr<::RenderPassInterface>> buildRenderPasses() override;

    struct TileRenderDescription {
        int32_t renderIndex;
        size_t sourceHash;
        std::vector<std::shared_ptr<::RenderObjectInterface>> renderObjects;
        std::shared_ptr<MaskingObjectInterface> maskingObject;
        bool isModifyingMask;
        bool selfMasked;
        int32_t renderPassIndex;
        RenderPassStencilOptions stencilOptions;
        Tiled2dMapTileInfo tileInfo;
        std::string layerIdentifier;
        std::optional<std::string> maskSource;
        std::optional<std::string> maskLayerIdentifier;
        bool maskInverseRead;
        bool isRasterMask;
        bool isSymbol = false;
        std::shared_ptr<const RenderPassCoverage> coverage;

        TileRenderDescription(int32_t layerIndex, size_t sourceHash, int32_t zoomIdentifier,
                              const std::vector<std::shared_ptr<::RenderObjectInterface>> &renderObjects,
                              const std::shared_ptr<MaskingObjectInterface> &maskingObject, bool isModifyingMask, bool selfMasked,
                              int32_t renderPassIndex, const RenderPassStencilOptions &stencilOptions,
                              const Tiled2dMapVersionedTileInfo &tileInfo,
                              const VectorLayerDescription &layerDescription)
            : renderIndex((layerIndex << 16) + zoomIdentifier)
            , sourceHash(sourceHash)
            , renderObjects(renderObjects)
            , maskingObject(maskingObject)
            , isModifyingMask(isModifyingMask)
            , selfMasked(selfMasked)
            , renderPassIndex(renderPassIndex)
            , stencilOptions(stencilOptions)
            , tileInfo(tileInfo.tileInfo)
            , layerIdentifier(layerDescription.identifier)
            , maskSource(layerDescription.maskSource)
            , maskLayerIdentifier(layerDescription.maskLayerIdentifier)
            , maskInverseRead(layerDescription.maskInverseRead)
            , isRasterMask(layerDescription.isRasterMask) {}

        TileRenderDescription(int32_t renderIndex, size_t sourceHash,
                              const std::vector<std::shared_ptr<::RenderObjectInterface>> &renderObjects,
                              const std::shared_ptr<MaskingObjectInterface> &maskingObject, bool isModifyingMask, bool selfMasked,
                              int32_t renderPassIndex, const RenderPassStencilOptions &stencilOptions,
                              const Tiled2dMapVersionedTileInfo &tileInfo,
                              const VectorLayerDescription &layerDescription)
            : renderIndex(renderIndex)
            , sourceHash(sourceHash)
            , renderObjects(renderObjects)
            , maskingObject(maskingObject)
            , isModifyingMask(isModifyingMask)
            , selfMasked(selfMasked)
            , renderPassIndex(renderPassIndex)
            , stencilOptions(stencilOptions)
            , tileInfo(tileInfo.tileInfo)
            , layerIdentifier(layerDescription.identifier)
            , maskSource(layerDescription.maskSource)
            , maskLayerIdentifier(layerDescription.maskLayerIdentifier)
            , maskInverseRead(layerDescription.maskInverseRead)
            , isRasterMask(layerDescription.isRasterMask) {}
    };

    virtual void onRenderPassUpdate(const std::string &source, bool isSymbol,
                                    const std::vector<std::shared_ptr<TileRenderDescription>> &renderDescription,
                                    std::unordered_set<Tiled2dMapTileInfo> readyTiles = {});

    virtual void onAdded(const std::shared_ptr<::MapInterface> &mapInterface, int32_t layerIndex) override;

    virtual void onRemoved() override;

    virtual void pause() override;

    virtual void resume() override;

    virtual void setAlpha(float alpha) override;

    virtual float getAlpha() override;

    void forceReload() override;

    void setErrorManager(const std::shared_ptr<ErrorManager> &errorManager) override;

    void onTilesUpdated(const std::string &layerName, VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos) override;
    void onLoadingTilesUpdated(const std::string &layerName, std::vector<::RectCoord> loadingTileBounds) override;

    void onTilesUpdated(const std::string &sourceName, VectorSet<Tiled2dMapVectorTileInfo> currentTileInfos) override;

    virtual void setScissorRect(const std::optional<::RectI> &scissorRect) override;

    void setSelectionDelegate(const std::shared_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> &selectionDelegate) override;

    void setSelectionDelegate(const std::weak_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> &selectionDelegate);

    std::shared_ptr<VectorLayerDescription> getLayerDescriptionWithIdentifier(std::string identifier);

    void updateLayerDescription(std::shared_ptr<VectorLayerDescription> layerDescription);

    void updateLayerDescriptions(const std::vector<std::shared_ptr<VectorLayerDescription>> &layerDescriptions);

    std::optional<std::shared_ptr<FeatureContext>> getFeatureContext(int64_t identifier);

    LayerReadyState isReadyToRenderOffscreen() override;

    void setMinZoomLevelIdentifier(std::optional<int32_t> value) override;

    std::optional<int32_t> getMinZoomLevelIdentifier() override;

    void setMaxZoomLevelIdentifier(std::optional<int32_t> value) override;

    std::optional<int32_t> getMaxZoomLevelIdentifier() override;

    void performClick(const Coord &coord) override;

    // Touch Interface
    bool onTouchDown(const Vec2F &posScreen) override;

    bool onClickUnconfirmed(const Vec2F &posScreen) override;

    bool onClickConfirmed(const Vec2F &posScreen) override;

    bool onDoubleClick(const Vec2F &posScreen) override;

    bool onLongPress(const Vec2F &posScreen) override;

    bool onHover(const Vec2F &posScreen) override;

    bool onHoverComplete() override;

    bool onMove(const Vec2F &deltaScreen, bool confirmed, bool doubleClick) override;

    bool onMoveComplete() override;

    bool onOneFingerDoubleClickMoveComplete() override;

    bool onTwoFingerClick(const Vec2F &posScreen1, const Vec2F &posScreen2) override;

    bool onTwoFingerMove(const std::vector<::Vec2F> &posScreenOld, const std::vector<::Vec2F> &posScreenNew) override;

    bool onTwoFingerMoveComplete() override;

    bool onScroll(const Vec2F &posScreen, float scrollDelta) override;

    std::vector<VectorLayerFeatureCoordInfo> getVisiblePointFeatureContexts(float paddingPc,
                                                                            const std::optional<std::string> &sourceLayer) override;

    void clearTouch() override;

    virtual std::optional<std::string> getStyleMetadataJson() override;

    virtual void setFeatureState(const std::string &identifier,
                                 const std::unordered_map<std::string, VectorLayerFeatureInfoValue> &properties) override;

    virtual void setGlobalState(const std::unordered_map<std::string, VectorLayerFeatureInfoValue> &properties) override;

    void invalidateCollisionState();

    void invalidateTilesState();

    virtual void reloadDataSource(const std::string &sourceName) override;

    virtual void reloadLocalDataSource(const std::string &sourceName, const std::string &geoJson) override;

    void reloadLocalGeobufDataSource(const std::string &sourceName, const ::djinni::DataRef &data) override;

    virtual void setReadyStateListener(const /*not-null*/ std::shared_ptr<::Tiled2dMapReadyStateListener> &listener) override;

    StringInterner& getStringInterner() { return *stringTable; }
    const StringInterner& getStringInterner() const { return *stringTable; }

    void setRasterRendering(const std::string &identifier, const std::shared_ptr<RasterRenderingInterface> &rendering) override;
    std::shared_ptr<RasterRenderingInterface> getRasterRendering(const std::string &identifier);

    std::shared_ptr<Tiled2dMapElevationProvider> getElevationProvider() { return std::atomic_load(&sharedElevationProvider); }
    std::shared_ptr<TerrainHeightField> getTerrainHeightField() { return std::atomic_load(&heightField); }

    // True when the style's background draws terrain-following tiles that write the terrain depth
    // (3d with terrain on a backend with the displaced colour shader); displaced raster tiles then
    // only test against that depth, see RasterShaderInterface::setDrapedDepth.
    bool drapesOverTerrainDepth() const { return terrainBackgroundActive.load(); }

	protected:
    void updateDepthRenderingRequirement();
    virtual void setMapDescription(const std::shared_ptr<VectorMapDescription> &mapDescription);

    virtual std::shared_ptr<Tiled2dMapVectorLayerConfig> getLayerConfig(const std::shared_ptr<VectorMapSourceDescription> &source);
    virtual std::shared_ptr<Tiled2dMapVectorLayerConfig> getGeoJSONLayerConfig(const std::string &sourceName,
                                                                               const std::shared_ptr<GeoJSONVTInterface> &source);

    virtual void loadSpriteData(SpriteSourceDescription spriteSoure, int scale, bool fromLocal = true);

    virtual void didLoadSpriteData(std::string spriteId, std::shared_ptr<SpriteData> spriteData, std::shared_ptr<::TextureHolderInterface> spriteTexture);

    virtual void didFailSpriteData(std::string spriteId);

    LayerReadyState getSpriteReadyState();

    void enableAnimations(bool enabled) override;

    std::unordered_map<std::string, Actor<Tiled2dMapVectorSource>> vectorTileSources;
    std::vector<Actor<Tiled2dMapRasterSource>> rasterTileSources;

    // set when the style defines a terrain with a raster-dem source; the elevation
    // source itself is part of rasterTileSources and identified by elevationSourceId
    std::shared_ptr<Tiled2dMapElevationProvider> elevationProvider;
    std::shared_ptr<Tiled2dMapElevationProvider> sharedElevationProvider;
    std::shared_ptr<MapTerrain> mapTerrain;
    std::atomic_bool terrainConsumerActive = false;
    std::optional<std::string> elevationSourceId;
    int32_t elevationCoordinateSystemIdentifier = 0;
    WeakActor<Tiled2dMapRasterSource> elevationSource;
    // shared GPU height field fed by the elevation source, sampled by every draped object
    std::shared_ptr<TerrainHeightField> heightField;
    void onHeightFieldReferenceChanged();
    void onMapTerrainChanged();
    void onMapTerrainTilesUpdated(const VectorSet<Tiled2dMapRasterTileInfo> &tiles);

    const std::vector<std::shared_ptr<::LoaderInterface>> loaders;
    // StringInterner is conceptually scoped to a vector layer.
    // It's kept as a shared_ptr here because some sub-components (in
    // particular, GeoJsonVT) need a reference to this but are constructed
    // before the vector layer.
    std::shared_ptr<StringInterner> stringTable;

    virtual std::optional<TiledLayerError> loadStyleJson();
    virtual std::optional<TiledLayerError> loadStyleJsonRemotely();
    virtual std::optional<TiledLayerError> loadStyleJsonLocally(std::string styleJsonString);

  protected:
    std::optional<std::string> metadata = std::nullopt;

    std::atomic_bool isLoadingStyleJson = false;
    virtual void didLoadStyleJson(const std::optional<TiledLayerError> &error);

  private:
    void reloadLocalGeometry(const std::string &sourceName, const std::shared_ptr<GeoJson> &geoJson);

    std::mutex rasterRenderingMutex;
    std::unordered_map<std::string, std::shared_ptr<RasterRenderingInterface>> rasterRenderings;

    friend class LoadingLayerTestAccess;
    void applyPendingFeatureStates();
    std::unordered_map<std::string, std::unordered_map<std::string, VectorLayerFeatureInfoValue>> pendingFeatureStates;

    void pregenerateRenderPasses();

    void scheduleStyleJsonLoading(int64_t delay = 0);
    std::optional<TiledLayerError> applyStyleJsonResult(const Tiled2dMapVectorLayerParserResult &result,
                                                       const std::string &url);
    void setStyleLoadingError(const std::optional<TiledLayerError> &error);
    void notifyStyleLoadingErrors();

    // Generation checks invalidate queued retries and results arriving after removal/re-addition.
    uint64_t styleLoadGeneration = 0;
    uint64_t activeStyleLoadGeneration = 0;
    int64_t styleRetryDelay = 1000;
    std::optional<TiledLayerError> styleLoadingError;
    std::deque<std::function<void()>> styleErrorNotifications;
    bool isNotifyingStyleErrors = false;

    void initializeVectorLayer();
    void finishVectorLayerInitialization();
    bool sourcesInitialized = false;

    void applyGlobalOrFeatureStateIfPossible(StateType type);

    void resume(bool setupManagers);

    int32_t layerIndex = -1;

    const std::unordered_map<std::string, std::string> sourceUrlParams;

    const std::string layerName;
    const std::optional<Tiled2dMapZoomInfoOverrides> zoomInfoOverrides;
    std::optional<std::string> remoteStyleJsonUrl;
    std::optional<std::string> fallbackStyleJsonString;

    std::recursive_mutex mapDescriptionMutex;
    std::shared_ptr<VectorMapDescription> mapDescription;
    std::unordered_map<std::string, std::variant<std::string, ::djinni::DataRef>> pendingLocalDataSources;

    bool persistingSymbolPlacement;

    std::shared_ptr<Tiled2dMapVectorBackgroundSubLayer> backgroundLayer;
    std::atomic_bool terrainBackgroundActive = false;

    std::unordered_map<std::string, std::shared_ptr<Tiled2dMapVectorLayerConfig>> layerConfigs;

    const std::shared_ptr<FontLoaderInterface> fontLoader;
    Actor<FontProviderManager> fontProviderManager;

    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceTileDataManager>> sourceDataManagers;
    std::unordered_map<std::string, Actor<Tiled2dMapVectorSourceSymbolDataManager>> symbolSourceDataManagers;
    Actor<Tiled2dMapVectorSourceSymbolCollisionManager> collisionManager;
    std::atomic_bool prevCollisionStillValid = false;
    std::atomic_bool tilesStillValid = false;
    std::shared_ptr<Tiled2dMapVectorInteractionManager> interactionManager;

    int64_t lastDataManagerUpdate = 0;
    int64_t lastCollitionCheck = 0;
    std::vector<float> lastSymbolPlacementVpMatrix;
    Vec2I lastSymbolPlacementViewportSize = {0, 0};
    double lastDataManagerZoom = 0;
    Vec2I lastDataManagerViewportSize = {0, 0};
    std::atomic_bool isAnimating = false;
    std::atomic_bool tilesRequireInvalidate = false;

    std::shared_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> strongSelectionDelegate;
    std::weak_ptr<Tiled2dMapVectorLayerSelectionCallbackInterface> selectionDelegate;
    std::shared_ptr<Tiled2dMapVectorLayerLocalDataProviderInterface> localDataProvider;

    std::recursive_mutex renderPassMutex;
    bool renderPassesDirty = false;
    std::vector<std::shared_ptr<RenderPassInterface>> currentRenderPasses;

    struct SourceRenderDescriptions {
        std::vector<std::shared_ptr<TileRenderDescription>> renderDescriptions;
        std::vector<std::shared_ptr<TileRenderDescription>> symbolRenderDescriptions;
        std::unordered_set<Tiled2dMapTileInfo> readyTiles;
    };

    std::unordered_map<std::string, SourceRenderDescriptions> sourceRenderDescriptionMap;

    std::atomic_bool isResumed = false;

    float alpha = 1.0;
    std::optional<::RectI> scissorRect = std::nullopt;

    std::unordered_map<std::string, std::pair<std::shared_ptr<SpriteData>, std::shared_ptr<::TextureHolderInterface>>> sprites;
    std::unordered_set<std::string> failedSpriteIds;

    std::shared_ptr<Tiled2dMapVectorStateManager> featureStateManager;
    std::unordered_set<InternedString> pendingGlobalKeys;
    std::atomic_flag noPendingStateUpdate = ATOMIC_FLAG_INIT;
    std::shared_ptr<Tiled2dMapVectorLayerSymbolDelegateInterface> symbolDelegate;

    void updateReadyStateListenerIfNeeded();

    static bool isCoveredByReadyTiles(const Tiled2dMapTileInfo &tile,
                                      const std::unordered_set<Tiled2dMapTileInfo> &readyTiles);
    bool hasSatisfiedMaskDependency(const std::shared_ptr<TileRenderDescription> &description) const;
    static std::vector<std::shared_ptr<::RenderObjectInterface>> getRasterMaskRenderObjects(
            const std::unordered_map<std::string, std::vector<std::shared_ptr<TileRenderDescription>>> &rasterMaskRenderDescriptions,
            const std::string &maskLayerIdentifier);
    static RenderPass *addRenderPass(std::vector<std::shared_ptr<RenderPassInterface>> &passes,
                                     const RenderPassConfig &config,
                                     const std::vector<std::shared_ptr<::RenderObjectInterface>> &renderObjects,
                                     const std::shared_ptr<MaskingObjectInterface> &maskingObject,
                                     const RenderPassStencilOptions &stencilOptions);
    static void flushRenderObjects(std::vector<std::shared_ptr<RenderPassInterface>> &passes,
                                   std::vector<std::shared_ptr<::RenderObjectInterface>> &renderObjects,
                                   std::shared_ptr<MaskingObjectInterface> &lastMask,
                                   int32_t &lastRenderPassIndex,
                                   RenderPassStencilOptions &lastStencilOptions,
                                   const std::shared_ptr<RenderTargetInterface> &renderTarget);

    std::optional<LayerReadyState> lastReadyState;
    std::shared_ptr<::Tiled2dMapReadyStateListener> readyStateListener;

    std::mutex setupMutex;
    std::condition_variable setupCV;
    std::atomic_bool setupReady = false;
    bool animationsEnabled = true;
};
