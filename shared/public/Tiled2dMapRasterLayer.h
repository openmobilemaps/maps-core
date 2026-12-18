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

#include "LayerInterface.h"
#include "RasterRenderingInterface.h"
#include "Textured2dLayerObject.h"
#include "Tiled2dMapLayer.h"
#include "Tiled2dMapRasterLayerCallbackInterface.h"
#include "TavIndexInterface.h"
#include "Tiled2dMapRasterLayerInterface.h"
#include "Tiled2dMapRasterSource.h"
#include "Tiled2dMapRasterSourceListener.h"
#include "Tiled2dMapRasterLayerCallbackInterface.h"
#include "PolygonMaskObject.h"
#include "ShaderProgramInterface.h"
#include "Tiled2dMapLayerMaskWrapper.h"
#include <mutex>
#include <unordered_map>
#include <map>
#include <atomic>
#include "Actor.h"
#include "VectorSet.h"

class GraphicsObjectFactoryInterface;
class MaskingObjectInterface;
class RasterShaderInterface;
class RenderObjectInterface;
class RenderingContextInterface;
class ShaderFactoryInterface;
class MapTerrain;
class TerrainHeightField;


class Tiled2dMapRasterLayer : public Tiled2dMapLayer,
                              public SimpleTouchInterface,
                              public Tiled2dMapRasterLayerInterface,
                              public ActorObject,
                              public Tiled2dMapRasterSourceListener {
public:
    Tiled2dMapRasterLayer(const std::shared_ptr<::Tiled2dMapLayerConfig> &layerConfig,
                          const std::vector<std::shared_ptr<::LoaderInterface>> & tileLoaders,
                          bool registerToTouchHandler = true,
                          bool visualizeSampling = false);

    Tiled2dMapRasterLayer(const std::shared_ptr<::Tiled2dMapLayerConfig> &layerConfig,
                          const std::vector<std::shared_ptr<::LoaderInterface>> & tileLoaders,
                          const std::shared_ptr<::MaskingObjectInterface> &mask,
                          bool registerToTouchHandler = true);

    Tiled2dMapRasterLayer(const std::shared_ptr<::Tiled2dMapLayerConfig> &layerConfig,
                          const std::vector<std::shared_ptr<::LoaderInterface>> &tileLoader,
                          const std::shared_ptr<::ShaderProgramInterface> &shader,
                          bool registerToTouchHandler = true);

    virtual void onAdded(const std::shared_ptr<::MapInterface> &mapInterface, int32_t layerIndex) override;

    virtual void onRemoved() override;

    virtual std::shared_ptr<::LayerInterface> asLayerInterface() override;

    virtual void update() override;

    virtual std::vector<std::shared_ptr<::RenderPassInterface>> buildRenderPasses() override;

    virtual void pause() override;

    virtual void resume() override;

    virtual void setupTiles();

    virtual void generateRenderPasses();

    virtual void setCallbackHandler(const std::shared_ptr<Tiled2dMapRasterLayerCallbackInterface> &handler) override;

    virtual std::shared_ptr<Tiled2dMapRasterLayerCallbackInterface> getCallbackHandler() override;

    virtual void removeCallbackHandler() override;

    virtual void setAlpha(float alpha) override;
    
    virtual float getAlpha() override;
    
    void setRendering(const std::shared_ptr<RasterRenderingInterface> &rendering) override;

    virtual void setStyle(const ::RasterShaderStyle & style) override;
    
    virtual ::RasterShaderStyle getStyle() override;

    virtual void setMinZoomLevelIdentifier(std::optional<int32_t> value) override;

    virtual std::optional<int32_t> getMinZoomLevelIdentifier() override;

    virtual void setMaxZoomLevelIdentifier(std::optional<int32_t> value) override;

    virtual std::optional<int32_t> getMaxZoomLevelIdentifier() override;

    bool onClickConfirmed(const Vec2F &posScreen) override;

    bool onLongPress(const Vec2F &posScreen) override;

    virtual void setMaskingObject(const std::shared_ptr<::MaskingObjectInterface> &maskingObject) override;

    virtual void setScissorRect(const std::optional<::RectI> &scissorRect) override;

    virtual void setT(int32_t t) override;

    bool shouldLoadTile(const Tiled2dMapTileInfo &tileInfo);

    bool shouldKeepTile(const Tiled2dMapTileInfo &tileInfo);

    virtual std::shared_ptr<::Tiled2dMapLayerConfig> getConfig() override;
                                  
    void onTilesUpdated(const std::string &layerName, VectorSet<Tiled2dMapRasterTileInfo> currentTileInfos) override;

    virtual void setReadyStateListener(const /*not-null*/ std::shared_ptr<::Tiled2dMapReadyStateListener> & listener) override;

    void set3dSubdivisionFactor(int32_t factor) override;

    void setBlendMode(::BlendMode blendMode) override;

    void setMinMagFilter(TextureFilterType filterType) override;

    void setUseMaskTileGeometry(bool enabled) override;

    void setTileLoadingPaused(bool paused) override;

    void setTileAvailability(const /*nullable*/ std::shared_ptr<::TavIndexInterface> &availability) override;

    void setTileAvailabilityUrl(const std::optional<std::string> &url) override;

    void setZoomLevelScaleFactor(float value) override;

private:
    virtual void enableAnimations(bool enabled) override;


protected:
    virtual LayerReadyState isReadyToRenderOffscreen() override;
    struct RasterRenderPassEntry {
        std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;
        std::shared_ptr<MaskingObjectInterface> mask;
        bool isPassMasked;
    };

    virtual std::shared_ptr<RasterShaderInterface> createRasterShaderForTile(
        const std::shared_ptr<ShaderFactoryInterface> &shaderFactory,
        const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory,
        bool is3D, bool useGeometryMask);

    // Tile-aware extension point for renderers that need configured source bounds.
    // Existing raster layers continue through createRasterShaderForTile.
    virtual std::shared_ptr<RasterShaderInterface> createRasterShaderForTileWithBounds(
        const RectCoord &bounds,
        const std::shared_ptr<ShaderFactoryInterface> &shaderFactory,
        const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory,
        bool is3D, bool useGeometryMask);

    std::shared_ptr<RasterShaderInterface> createRenderingShaderForTile(
        const RectCoord &bounds, bool is3D, bool hardwareTessellation, bool useGeometryMask, float tileOverlap);

    virtual std::shared_ptr<Quad2dInterface> createQuadForTile(
        const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory,
        const std::shared_ptr<RasterShaderInterface> &rasterShader,
        bool is3D);

    virtual void loadTileTextures(const std::shared_ptr<Textured2dLayerObject> &tileObject,
                                  const std::shared_ptr<RenderingContextInterface> &renderingContext,
                                  const Tiled2dMapRasterTileInfo &tileInfo);

    virtual bool useRenderPassMaskingFor3d() const;
    // Geometry layers reuse selected DEM tiles instead of loading imagery.
    virtual bool usesTerrainTileGeometry() const;
    virtual void setSourceMaskTileGeometryTileSelectionOptimization(bool enabled);

    virtual int32_t tileSubdivisionFactor(int32_t tileFactor) const;
    int32_t tileSubdivisionFactor(const Tiled2dMapRasterTileInfo &tile) const;
    int32_t maskSubdivisionFactor(const Tiled2dMapRasterTileInfo &tile) const;
    // Rebuilds tile geometry and masks after an input of their subdivision changed.
    void refreshTileSubdivision();
    int32_t subdivisionFactor = SUBDIVISION_FACTOR_3D_DEFAULT;
    // inputs of the subdivision bound that are not part of `layerConfig`
    std::atomic<float> zoomLevelScaleFactorOverride = std::numeric_limits<float>::quiet_NaN();
    std::atomic<bool> hasTileAvailability = false;

    bool usesMaskTileGeometry() const;
    bool usesTerrainEdgeGeometry() const;
    float tileRenderOverlap(bool is3D, bool geometryMask) const;
    bool usesStencilTileMasking() const;

    virtual void appendRenderPassesForRasterObjects(
        std::vector<std::shared_ptr<RenderPassInterface>> &renderPasses,
        const std::vector<RasterRenderPassEntry> &renderPassEntries,
        bool is3D);

    const std::shared_ptr<Tiled2dMapLayerConfig> layerConfig;

    std::optional<::RectI> scissorRect = std::nullopt;
    std::shared_ptr<::MaskingObjectInterface> mask;

    const std::vector<std::shared_ptr<::LoaderInterface>> tileLoaders;
    std::shared_ptr<ShaderProgramInterface> shader;
    const bool visualizeSampling;
    std::shared_ptr<RasterRenderingInterface> rendering;
    virtual bool isDisplacedRaster() const { return sharedTerrainActive; }

    Actor<Tiled2dMapRasterSource> rasterSource;
    // Kept so it survives the source being created later, in onAdded, or being recreated.
    std::shared_ptr<::TavIndexInterface> tileAvailability;
    uint64_t tileAvailabilityRequestGeneration = 0;
    void applyTileAvailability(const std::shared_ptr<TavIndexInterface> &availability);
                                  
    std::recursive_mutex updateMutex;
    std::map<Tiled2dMapRasterTileInfo, std::shared_ptr<Textured2dLayerObject>> tileObjectMap;
    std::unordered_map<Tiled2dMapVersionedTileInfo, Tiled2dMapLayerMaskWrapper> tileMaskMap;
    std::unordered_map<Tiled2dMapVersionedTileInfo, size_t> tileGeometryMaskHashes;
    std::map<Tiled2dMapVersionedTileInfo, int32_t> appliedTileSubdivisionFactors;
    std::recursive_mutex renderPassMutex;
    std::vector<std::shared_ptr<RenderPassInterface>> renderPasses;

    std::shared_ptr<Tiled2dMapRasterLayerCallbackInterface> callbackHandler;

    ::RasterShaderStyle style = RasterShaderStyle::DEFAULT_STYLE;
    bool animationsEnabled = true;
    bool registerToTouchHandler = true;

    ::BlendMode blendMode = BlendMode::NORMAL;

    std::vector<std::shared_ptr<MaskingObjectInterface>> newMaskObjects;
    std::vector<std::shared_ptr<MaskingObjectInterface>> obsoleteMaskObjects;
    std::vector<std::pair<Tiled2dMapRasterTileInfo, std::shared_ptr<Textured2dLayerObject>>> tilesToSetup;
    std::vector<std::pair<Tiled2dMapRasterTileInfo, std::shared_ptr<Textured2dLayerObject>>> tilesToClean;
    std::map<Tiled2dMapVersionedTileInfo, Tiled2dMapRasterTileInfo> tileStateUpdates;
    struct PendingTileGraphics {
        std::shared_ptr<Textured2dLayerObject> object;
        std::optional<int32_t> subdivision;
        std::optional<Textured2dLayerObject::PreparedPolygonGeometry> polygon;
    };
    std::map<Tiled2dMapVersionedTileInfo, PendingTileGraphics> pendingTileGraphics;
    void applyPendingTileGraphics(); // Called under updateMutex on the graphics thread.

    void updateReadyStateListenerIfNeeded();
    std::optional<LayerReadyState> lastReadyState;
    std::shared_ptr<::Tiled2dMapReadyStateListener> readyStateListener;

private:
    void onMapTerrainChanged();
    void resetTileGraphics();
    void applySharedTerrainToTiles();
    void applySharedTerrainToTile(const std::shared_ptr<Textured2dLayerObject> &tileObject,
                                  const ::RectCoord &bounds);
    void applySharedTerrainToMask(const std::shared_ptr<PolygonMaskObject> &tileMask,
                                  const ::RectCoord &bounds);

    std::shared_ptr<MapTerrain> terrainConsumer;
    std::shared_ptr<TerrainHeightField> sharedHeightField;
    // The map terrain's elevations, given to the raster source so a terrain pose selects tiles by slope and horizon.
    std::shared_ptr<Tiled2dMapElevationProvider> selectionElevationProvider;
    bool sharedTerrainActive = false;

    const static int32_t SUBDIVISION_FACTOR_3D_DEFAULT = 5;

    TextureFilterType textureFilterType = TextureFilterType::LINEAR;
    std::optional<bool> useMaskTileGeometry;
};
