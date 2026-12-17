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

#include "BaseGraphicsObjectOpenGl.h"
#include "IndexedGeometryOpenGl.h"
#include "GraphicsObjectInterface.h"
#include "MaskingObjectInterface.h"
#include "OpenGlContext.h"
#include "OpenGlHelper.h"
#include "PolygonGroup2dInterface.h"
#include "RenderLineDescription.h"
#include "ShaderProgramInterface.h"
#include "BaseShaderProgramOpenGl.h"
#include "TextureAttachment.h"
#include "opengl_wrapper.h"
#include <mutex>

class PolygonGroup2dOpenGl : public BaseGraphicsObjectOpenGl,
                             public MaskingObjectInterface,
                             public PolygonGroup2dInterface,
                             public std::enable_shared_from_this<PolygonGroup2dOpenGl> {
  public:
    PolygonGroup2dOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader);

    virtual ~PolygonGroup2dOpenGl() {}

    // PolygonGroup2dInterface

    std::shared_ptr<IndexedGeometryInterface> getGeometry() override;
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &geometry) override;
    void pause() override;


    virtual void setVertices(const ::SharedBytes & vertices, const ::SharedBytes & indices, const ::Vec3D & origin) override;

    virtual void setTerrainDisplacement(bool enabled, float heightOffset) override;

    virtual std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override;

    virtual std::shared_ptr<MaskingObjectInterface> asMaskingObject() override;

    // GraphicsObjectInterface

    virtual bool isReady() override;

    virtual void setup(const std::shared_ptr<::RenderingContextInterface> &context) override;

    virtual void clear() override;

    virtual void render(const std::shared_ptr<::RenderingContextInterface> &context, const ::RenderPassConfig &renderPass,
                        int64_t vpMatrix, int64_t mMatrix, const ::Vec3D & origin, bool isMasked,
                        double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) override;

    virtual void renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context, const ::RenderPassConfig &renderPass,
                              int64_t vpMatrix, int64_t mMatrix, const ::Vec3D & origin,
                              double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) override;

    virtual void setIsInverseMasked(bool inversed) override;

    void setDebugLabel(const std::string &label) override;

protected:

    virtual void removeGlBuffers();
    virtual size_t vertexStride(bool extruded) const { return (extruded ? 16 : 4) * sizeof(GLfloat); }
    virtual void setupAdditionalAttributes() {}
    virtual void bindAdditionalTextures() {}

    std::shared_ptr<BaseShaderProgramOpenGl> shaderProgram;
    std::string programName;
    int program = 0;

    int mMatrixHandle;
    GLint discardTransparentHandle = -1;
    int originOffsetHandle;
    int scaleFactorHandle;
    int positionHandle;
    int styleIndexHandle;

    int tileOriginHandle = -1;
    bool terrainDisplacementEnabled = false;
    float terrainDisplacementOffset = 0.0f;

    GLuint vao;
    GLuint attribBuffer;
    GLuint indexBuffer;
    size_t polygonIndicesSize;
    std::shared_ptr<IndexedGeometryOpenGl> geometry;
    std::shared_ptr<IndexedGeometryOpenGl> boundGeometry;
    bool glDataBuffersGenerated = false;
    Vec3D polygonOrigin = Vec3D(0.0, 0.0, 0.0);

    bool dataReady = false;
    bool ready = false;
    bool useTessellation = false;
    std::recursive_mutex dataMutex;

    bool isMaskInversed = false;
};
