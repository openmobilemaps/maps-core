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

#include "Tiled2dMapVectorTile.h"
#include "RasterVectorLayerDescription.h"
#include "Textured2dLayerObject.h"
#include "RectD.h"
#include "RasterRenderingInterface.h"
#include <unordered_map>

#include <optional>
#include <utility>

class Tiled2dMapVectorRasterTile : public Tiled2dMapVectorTile, public std::enable_shared_from_this<Tiled2dMapVectorRasterTile> {
public:
    Tiled2dMapVectorRasterTile(const std::weak_ptr<MapInterface> &mapInterface,
                               const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                               const Tiled2dMapVersionedTileInfo &tileInfo,
                               const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                               const std::shared_ptr<RasterVectorLayerDescription> &description,
                               const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                               const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager);

    void updateRasterLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                      const Tiled2dMapVectorTileDataRaster &tileData) override;

    bool update() override;

    virtual std::vector<std::shared_ptr<RenderObjectInterface>> generateRenderObjects() override;
    std::vector<std::pair<int32_t, std::vector<std::shared_ptr<RenderObjectInterface>>>> generateRenderObjectGroups();

    void clear() override;
    void setup() override;

    void pause() override;
    void resume() override;

    void setAlpha(float alpha) override;

    float getAlpha() override;

    void setZoomLevelFade(const Tiled2dMapTileFadeInfo &zoomLevelFadeInfo) override;

    virtual void setRasterTileData(const Tiled2dMapVectorTileDataRaster &tileData) override;

    void setRasterTileMask(const std::vector<PolygonCoord> &masks) override;

    void setSpriteData(const std::string &spriteId, const std::shared_ptr<SpriteData> &spriteData, const std::shared_ptr<TextureHolderInterface> &spriteTexture) override;

    void setupTile(const Tiled2dMapVectorTileDataRaster tileData);

    bool performClick(const Coord &coord) override;

    void updateTerrainDisplacement(std::optional<bool> draped) override;
    int32_t getTerrainMeshSegments() const override;

    bool hasRequiredElevation() const;

    // The drape decision last reported through tileIsReady, nullopt for tiles that cannot follow terrain.
    // The source manager renders the tile by this decision, see Tiled2dMapVectorSourceTileDataManager.
    std::optional<bool> getReportedTerrainDisplacement() const;
    // True while the tile has not decided whether it drapes over an existing height field, for example
    // because its DEM is still loading. The source manager does not count it as ready, so the source keeps
    // the tiles it would replace.
    bool awaitsTerrainDecision() const;

private:
    std::optional<std::pair<std::shared_ptr<TextureHolderInterface>, RectD>> resolveLookupTexture();
    std::optional<RasterShaderStyle> getTextureLookupStyle(const RasterShaderStyle &baseStyle, double zoomIdentifier);
    void applyElevation();
    bool wantsTerrainCapability() const;
    void buildTileObjects();
    void rebuildTileObjects(bool terrainCapable);
    std::optional<std::vector<PolygonCoord>> lastRasterTileMasks;

    std::shared_ptr<Textured2dLayerObject> tileObject;
    std::shared_ptr<Textured2dLayerObject> overlayTileObject;
    std::shared_ptr<TextureHolderInterface> tileData;
    // Geometry can follow terrain; terrainDisplacement controls whether it currently does.
    bool isTerrainCapable = false;
    // quad path with a patch grid (no skirts): the tile follows the terrain depth reference
    bool usesPatchGrid = false;
    int32_t appliedSubdivisionFactor = -1;
    // Refined segments of the fixed mesh; 0 while the base subdivision applies.
    int32_t fixedMeshSegments = 0;
    // Mesh segments last reported through tileIsReady; unset until the tile is set up.
    std::optional<int32_t> reportedMeshSegments;
    // Drape decision last reported through tileIsReady.
    std::optional<bool> reportedTerrainDisplacement;
    void applyDisplacedSubdivision();
    // Segments per edge of the fixed mesh before any refinement for coarse tiles.
    int32_t baseTerrainMeshSegments() const;
    // Sets the fixed mesh (no patch grid) to the given segments per edge, see updateTerrainDisplacement.
    void applyFixedMeshSegments(int32_t segments);
    void reportReady();
    std::optional<bool> terrainDisplacement;
    std::shared_ptr<RasterRenderingInterface> rendering;
    std::unordered_map<std::string, std::pair<std::shared_ptr<SpriteData>, std::shared_ptr<TextureHolderInterface>>> sprites;

    UsedKeysCollection usedKeys;
    bool isStyleZoomDependant = true;
    bool isStyleStateDependant = true;
    std::optional<double> lastZoom = std::nullopt;
    bool isVisible = true;

    std::optional<RasterShaderStyle> lastStyle;
    std::optional<RasterShaderStyle> lastOverlayStyle;
    Tiled2dMapTileFadeInfo zoomLevelFadeInfo;
    std::optional<float> lastZoomLevelAlpha = std::nullopt;
    std::optional<float> lastOverlayZoomLevelAlpha = std::nullopt;

    Tiled2dMapZoomInfo zoomInfo;

    int32_t subdivisionFactor = 3;
    // 2^5 segments; the skirt (textured polygon) path subdivides on the CPU with 16-bit indices,
    // which overflow beyond this
    int32_t displacedSubdivisionFactor = 5;

    static constexpr int32_t overlayRenderIndexOffset = 1 << 14;
};
