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

#include "Coord.h"
#include <array>
#include <map>
#include <optional>
#include "LineStyle.h"
#include "CoordinateConversionHelperInterface.h"
#include "LayerObjectInterface.h"
#include "RenderConfig.h"
#include "Vec2D.h"
#include "LineGroupShaderInterface.h"
#include "LineGroup2dLayerObject.h"
#include "ShaderLineStyle.h"
#include "LineTerrainMesh.h"
struct ElevationTileReference;

class Line2dLayerObject : public LayerObjectInterface {
  public:
    Line2dLayerObject(const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                      const std::shared_ptr<LineGroup2dInterface> &line,
                      const std::shared_ptr<LineGroupShaderInterface> &shader,
                      bool is3d);

    ~Line2dLayerObject() override;

    virtual void update() override;

    virtual std::vector<std::shared_ptr<RenderConfigInterface>> getRenderConfig() override;

    void setPositions(const std::vector<Coord> &positions);
    void setPositions(const std::vector<Coord> &positions, const std::vector<ElevationTileReference> &elevationTiles);
    void setPositions(const std::vector<Coord> &positions, const Vec3D & origin);

    void updateTerrain(const std::vector<ElevationTileReference> &elevationTiles);
    // Returns true when the first usable view needs a terrain snapshot for width sampling.
    bool updateTerrainView(const LineTerrainView &view);

    void setStyle(const LineStyle &style);

    void setHighlighted(bool highlighted);

    void setScalingFactor(float factor);

    std::shared_ptr<GraphicsObjectInterface> getLineObject();

    std::shared_ptr<ShaderProgramInterface> getShaderProgram();

private:
    void rebuildPositions(const std::vector<Coord> &positions, const std::vector<ElevationTileReference> &elevationTiles);
    std::vector<Coord> sourcePositions, terrainPositions;
    std::array<double, 4> terrainBounds{};
    std::map<std::array<double, 4>, bool> terrainCoverage;
    std::optional<std::vector<ElevationTileReference>> terrainTiles;
    std::vector<ElevationTileReference> terrainSnapshot;
    double maxTerrainHeight = 0;
    std::optional<LineTerrainView> terrainView;
    LineGeometryBuilder::Mesh<PackedLineVertex3d> terrainMesh;
    Vec3D terrainMeshOrigin{0, 0, 0};
    void uploadTerrainMesh();

    void setStyle(const LineStyle &style, bool highlighted);

  private:
    std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;
    std::shared_ptr<LineGroup2dInterface> line;
    std::shared_ptr<LineGroupShaderInterface> shader;
    std::vector<std::shared_ptr<RenderConfigInterface>> renderConfig;

    LineStyle style;
    bool highlighted;
    bool is3d;
};
