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

#include "PolygonGroupShaderInterface.h"
#include "Coord.h"
#include "PolygonStyle.h"
#include "CoordinateConversionHelperInterface.h"
#include "LayerObjectInterface.h"
#include "PolygonGroup2dInterface.h"
#include "RenderConfig.h"
#include "Vec2D.h"
#include "Vec2F.h"

class PolygonGroup2dLayerObject : public LayerObjectInterface {
  public:
    PolygonGroup2dLayerObject(const std::shared_ptr<CoordinateConversionHelperInterface> &conversionHelper,
                      const std::shared_ptr<PolygonGroup2dInterface> &polygon, const std::shared_ptr<PolygonGroupShaderInterface> &shader);

    ~PolygonGroup2dLayerObject(){};

    virtual void update() override;

    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &geometry) {
        polygon->setGeometry(geometry);
        sharedGeometry = geometry;
    }

    virtual std::vector<std::shared_ptr<RenderConfigInterface>> getRenderConfig() override;

    void setVertices(const std::vector<std::tuple<std::vector<::Coord>, int>> & vertices, const std::vector<uint16_t> & indices, bool is3d);

    void setVertices(const std::vector<float> &verticesBuffer, const std::vector<uint16_t> & indices, const Vec3D & origin);

    void setStyles(const std::vector<PolygonStyle> &styles);

    // drapes the objects onto the terrain height field (3d only), see set_terrain_displacement
    void setTerrainDisplacement(bool enabled, float heightOffset);

    std::shared_ptr<GraphicsObjectInterface> getPolygonObject();

    std::shared_ptr<ShaderProgramInterface> getShaderProgram();

  private:
    // Keep the C++ bridge handle alive too: native draws retain only the platform resource.
    std::shared_ptr<IndexedGeometryInterface> sharedGeometry;
    std::shared_ptr<CoordinateConversionHelperInterface> conversionHelper;
    std::shared_ptr<PolygonGroup2dInterface> polygon;
    std::shared_ptr<PolygonGroupShaderInterface> shader;
    std::shared_ptr<RenderConfigInterface> renderConfig;
};
