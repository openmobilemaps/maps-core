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

#include "LineGroupShaderInterface.h"
#include "Coord.h"
#include "LineStyle.h"
#include "CoordinateConversionHelperInterface.h"
#include "LayerObjectInterface.h"
#include "LineGroup2dInterface.h"
#include "RenderConfig.h"
#include "Vec2D.h"
#include "Vec3D.h"

class LineGroup2dLayerObject : public LayerObjectInterface {
  public:
    // Compact vertices omit distances: use only for solid styles, never dashes or dots.
    LineGroup2dLayerObject(const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                      const std::shared_ptr<LineGroup2dInterface> &line, const std::shared_ptr<LineGroupShaderInterface> &shader, bool is3d, bool compactVertices = false);

    ~LineGroup2dLayerObject(){};

    virtual void update() override;

    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &geometry) {
        line->setGeometry(geometry);
        sharedGeometry = geometry;
    }

    virtual std::vector<std::shared_ptr<RenderConfigInterface>> getRenderConfig() override;

    void setLines(const std::vector<std::tuple<std::vector<Vec2D>, int>> &lines, const int32_t systemIdentifier, const Vec3D & origin, LineCapType capType = LineCapType::BUTT, LineJoinType joinType = LineJoinType::MITER, bool optimizeForDots = false);

    void setLines(const std::vector<std::tuple<std::vector<Coord>, int>> &lines, const Vec3D & origin, LineCapType capType = LineCapType::BUTT, LineJoinType joinType = LineJoinType::MITER, bool optimizeForDots = false);

    std::vector<std::tuple<std::vector<Vec3D>, int>> convertLines(
        const std::vector<std::tuple<std::vector<Vec2D>, int>> &lines, int32_t systemIdentifier, const Vec3D &origin) const;

    void setStyles(const std::vector<LineStyle> &styles);

    // For line groups created with a simple line shader, which reads a smaller style struct and
    // ignores dashes, dotting, gaps and offsets. Mismatching the two is a silent memory error:
    // the shader memcpy's whatever it is handed.
    void setSimpleStyles(const std::vector<LineStyle> &styles);

    // drapes the objects onto the terrain height field (3d only), see set_terrain_displacement
    void setTerrainDisplacement(bool enabled, float heightOffset,
                                const std::shared_ptr<RenderingContextInterface> &context);

    // Prepared on the tile worker; activated only when this draw uses a DEM.
    void setDisplacedGeometry(const std::shared_ptr<IndexedGeometryInterface> &geometry) {
        displacedGeometry = geometry;
    }

    void setScalingFactor(float factor);

    std::shared_ptr<GraphicsObjectInterface> getLineObject();

    std::shared_ptr<ShaderProgramInterface> getShaderProgram();

  private:
    // Keep the C++ bridge handle alive too: native draws retain only the platform resource.
    std::shared_ptr<IndexedGeometryInterface> sharedGeometry;
    std::shared_ptr<IndexedGeometryInterface> displacedGeometry;
    bool displacedGeometryActive = false;
    void buildLines(const std::vector<std::tuple<std::vector<Vec3D>, int>> &renderCoords, const Vec3D & origin, LineCapType capType, LineJoinType joinType);
    void pushLineVertex(const Vec3D &p, const Vec3D &extrude, const float extrudeScale, const float side, const float prefixTotalLineLength, const int lineStyleIndex, const bool addTriangle, const bool reverse, uint32_t &vertexCount, int32_t &prePreIndex, int32_t &preIndex, std::vector<float> &lineAttributes, std::vector<uint32_t> &lineIndices);
    std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;
    std::shared_ptr<LineGroup2dInterface> line;
    std::shared_ptr<LineGroupShaderInterface> shader;
    std::shared_ptr<RenderConfigInterface> renderConfig;
    bool is3d;
    bool compactVertices;
};
