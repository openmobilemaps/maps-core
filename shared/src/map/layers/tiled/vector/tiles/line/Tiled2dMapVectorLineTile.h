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
#include "LineVectorLayerDescription.h"
#include "LineGroup2dLayerObject.h"
#include "ShaderLineStyle.h"
#include "ShaderSimpleLineStyle.h"
#include <array>

class Tiled2dMapVectorLineTile
        : public Tiled2dMapVectorTile,
          public std::enable_shared_from_this<Tiled2dMapVectorLineTile> {
public:
    Tiled2dMapVectorLineTile(const std::weak_ptr<MapInterface> &mapInterface,
                             const std::weak_ptr<Tiled2dMapVectorLayer> &vectorLayer,
                             const Tiled2dMapVersionedTileInfo &tileInfo,
                             const WeakActor<Tiled2dMapVectorLayerTileCallbackInterface> &tileCallbackInterface,
                             const std::shared_ptr<LineVectorLayerDescription> &description,
                             const std::shared_ptr<Tiled2dMapVectorLayerConfig> &layerConfig,
                             const std::shared_ptr<Tiled2dMapVectorStateManager> &featureStateManager);

    void updateVectorLayerDescription(const std::shared_ptr<VectorLayerDescription> &description,
                                const Tiled2dMapVectorTileDataVector &tileData) override;

    bool update() override;

    virtual std::vector<std::shared_ptr<RenderObjectInterface>> generateRenderObjects() override;

    virtual void clear() override;
    virtual void setup() override;
    
    virtual void pause() override;
    virtual void resume() override;

    virtual void setVectorTileData(const Tiled2dMapVectorTileDataVector &tileData) override;

    bool onClickConfirmed(const Vec2F &posScreen) override;

    bool performClick(const Coord &coord) override;

    void updateTerrainDisplacement(std::optional<bool> draped) override;
    int32_t getTerrainMeshSegments() const override { return renderMeshSegments; }

private:
    void addLines(const std::vector<std::vector<std::vector<std::tuple<std::vector<Vec2D>, int>>>> &styleIdLinesVector,
                  const std::vector<std::vector<std::vector<TileGeometryCache::Part>>> &geometryParts,
                  double subdivision);

    void setupLines(const std::vector<std::shared_ptr<GraphicsObjectInterface>> &newLineGraphicsObjects);

    void applyElevation();

    static const uint64_t maxNumLineVertices = std::numeric_limits<uint32_t>::max();

#ifdef OPENMOBILEMAPS_GL
    static const int maxStylesPerGroup = 32;
#else
    static const int maxStylesPerGroup = 256;
#endif

    std::vector<std::shared_ptr<LineGroupShaderInterface>> shaders;
    std::vector<LineCapType> capTypes;
    std::vector<LineJoinType> joinTypes;
    std::vector<bool> dotted;

    std::vector<std::shared_ptr<LineGroup2dLayerObject>> lines;
    std::vector<std::shared_ptr<RenderObjectInterface>> renderObjects;

    std::vector<std::vector<std::tuple<size_t, std::shared_ptr<FeatureContext>>>> featureGroups;

    std::vector<std::tuple<std::vector<std::vector<::Vec2D>>, std::shared_ptr<FeatureContext>>> hitDetection;

    UsedKeysCollection usedKeys;
    bool isStyleZoomDependant = true;
    bool isStyleStateDependant = true;
    std::optional<double> lastZoom = std::nullopt;
    bool isVisible = true;
    float selectionSizeFactor = 1.0f;

    std::vector<std::vector<ShaderLineStyle>> reusableLineStyles;
    std::vector<std::vector<ShaderSimpleLineStyle>> reusableSimpleLineStyles;
    std::unordered_map<size_t, std::pair<int, int>> styleHashToGroupMap;

    std::vector<std::shared_ptr<LineGroup2dLayerObject>> toClear;


    bool isSimpleLine;
    bool hasAnimatedLineStyles = false;
    std::shared_ptr<Value> cachedGradientExpression;
    std::unique_ptr<std::array<float, 256 * 4>> cachedGradient;
    bool gradientInitialized = false;
    double gradientZoom = 0;
    int32_t gradientState = 0;

    int32_t meshSegments = 0;
    // Metadata for renderObjects, which can outlive the next mesh build.
    int32_t renderMeshSegments = 0;
    bool builtWithElevation = false;
    void rebuildGeometry(const Tiled2dMapVectorTileDataVector &tileData);
    Tiled2dMapVectorTileDataVector lastTileData;
    std::optional<bool> terrainDisplacement;
};
