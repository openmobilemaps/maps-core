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
#include "MapInterface.h"
#include "PolygonExtrusionVectorLayerDescription.h"
#include "PolygonGroup2dLayerObject.h"
#include "PolygonCoord.h"
#include "PolygonExtrusionPatternGroup2dInterface.h"

class Tiled2dMapVectorPolygonExtrusionTile
        : public Tiled2dMapVectorTile,
          public std::enable_shared_from_this<Tiled2dMapVectorPolygonExtrusionTile> {
public:
    Tiled2dMapVectorPolygonExtrusionTile(const std::weak_ptr<MapInterface> &mapInterface,
                                const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                                const Tiled2dMapVersionedTileInfo &tileInfo,
                                const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                                const std::shared_ptr<PolygonExtrusionVectorLayerDescription> &description,
                                const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                                const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager,
                                const std::shared_ptr<SpriteData> &spriteData = nullptr,
                                const std::shared_ptr<TextureHolderInterface> &spriteTexture = nullptr);

    void updateVectorLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                const Tiled2dMapVectorTileDataVector &layerFeatures) override;

    bool update() override;

    virtual std::vector<std::shared_ptr<RenderObjectInterface>> generateRenderObjects() override;

    virtual void clear() override;
    virtual void setup() override;

    virtual void pause() override;
    virtual void resume() override;

    virtual void setVectorTileData(const Tiled2dMapVectorTileDataVector &tileData) override;

    bool onClickConfirmed(const Vec2F &posScreen) override;

    bool performClick(const Coord &coord) override;

    void setSpriteData(const std::string &spriteId, const std::shared_ptr<SpriteData> &data,
                       const std::shared_ptr<TextureHolderInterface> &texture) override;

    void updateTerrainDisplacement(std::optional<bool> draped) override;

private:

    struct ObjectDescriptions {
        std::vector<float> vertices;
        std::vector<uint16_t> indices;
        TileGeometryCache::Key geometryKey{TileGeometryCache::Kind::PolygonExtrusion};
    };

    void addPolygons(const std::vector<std::vector<ObjectDescriptions>> &styleGroupNewPolygonsVector, const Vec3D & origin);

    void setupPolygons(const std::vector<std::shared_ptr<GraphicsObjectInterface>> &newPolygonObjects);

    void applyElevation();
    void applySprite();
    void rebuildGeometry(const Tiled2dMapVectorTileDataVector &data);

    std::vector<std::shared_ptr<PolygonExtrusionPatternGroup2dInterface>> patternObjects;
    std::shared_ptr<SpriteData> spriteData;
    std::shared_ptr<TextureHolderInterface> spriteTexture;
    Tiled2dMapVectorTileDataVector sourceData;
    std::vector<std::pair<std::shared_ptr<FeatureContext>, double>> lineWidths;
    double patternMetersPerPixel = 1;


#ifdef OPENMOBILEMAPS_GL
    static const int maxStylesPerGroup = 16;
#else
    static const int maxStylesPerGroup = 256;
#endif

    std::vector<std::shared_ptr<PolygonGroupShaderInterface>> shaders;
    std::vector<std::shared_ptr<PolygonGroup2dLayerObject>> polygons;
    std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;
    std::vector<std::vector<std::tuple<size_t, std::shared_ptr<FeatureContext>>>> featureGroups;
    std::unordered_map<size_t, std::pair<int, int>> styleHashToGroupMap;
    UsedKeysCollection usedKeys;
    bool isStyleZoomDependant = true;
    bool isStyleStateDependant = true;

    std::optional<double> lastZoom = std::nullopt;
    int32_t lastState = 0;
    bool isVisible = true;

    std::vector<std::tuple<VectorTileGeometryHandler::TriangulatedPolygon, std::shared_ptr<FeatureContext>>> hitDetectionPolygons;

    std::vector<std::shared_ptr<PolygonGroup2dLayerObject>> toClear;

    std::optional<bool> terrainDisplacement;
};
