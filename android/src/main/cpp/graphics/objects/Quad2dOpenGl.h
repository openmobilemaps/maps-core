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
#include "TerrainMeshOpenGl.h"

#include "BaseGraphicsObjectOpenGl.h"
#include "GraphicsObjectInterface.h"
#include "MaskingObjectInterface.h"
#include "OpenGlContext.h"
#include "Quad2dInterface.h"
#include "ShaderProgramInterface.h"
#include "BaseShaderProgramOpenGl.h"
#include "SharedBytes.h"
#include "TextureAttachment.h"
#include "opengl_wrapper.h"
#include <mutex>
#include <vector>

class RasterShaderOpenGl;

class Quad2dOpenGl : public BaseGraphicsObjectOpenGl,
                     public MaskingObjectInterface,
                     public Quad2dInterface,
                     public std::enable_shared_from_this<Quad2dOpenGl> {
    friend class TexturedPolygonOpenGl;

  public:
    Quad2dOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader);

    ~Quad2dOpenGl(){};

    virtual bool isReady() override;

    virtual void setup(const std::shared_ptr<::RenderingContextInterface> &context) override;
    virtual void clear() override;

    virtual void pause() override;
    virtual void resume(const std::shared_ptr<::RenderingContextInterface> &context) override;

    virtual void renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context, const ::RenderPassConfig &renderPass,
                              int64_t vpMatrix, int64_t mMatrix, const ::Vec3D & origin, double screenPixelAsRealMeterFactor,
                              bool isScreenSpaceCoords) override;

    virtual void render(const std::shared_ptr<::RenderingContextInterface> &context, const ::RenderPassConfig &renderPass,
                        int64_t vpMatrix, int64_t mMatrix, const ::Vec3D & origin, bool isMasked,
                        double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) override;

    virtual void setFrame(const ::Quad3dD &frame, const ::RectD &textureCoordinates, const Vec3D &origin, bool is3D) override;
    void setTextureProjection(TextureProjection projection) override;

    void setSubdivisionFactor(int32_t factor) override;

    void setMinMagFilter(TextureFilterType filterType) override;

    virtual void loadTexture(const std::shared_ptr<::RenderingContextInterface> &context,
                             const std::shared_ptr<TextureHolderInterface> &textureHolder) override;

    virtual void loadTextures(const std::shared_ptr<::RenderingContextInterface> &context,
                              const std::shared_ptr<TextureHolderInterface> &textureHolder,
                              const std::shared_ptr<TextureHolderInterface> &lookupHolder) override;

    // terrain displacement is only supported by Quad2dTessellatedDisplacedOpenGl
    virtual void setTerrainDisplacement(bool enabled, float heightOffset) override {}

    virtual void removeTexture() override;

    virtual std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override;

    virtual std::shared_ptr<MaskingObjectInterface> asMaskingObject() override;

    virtual void setIsInverseMasked(bool inversed) override;

    void setDebugLabel(const std::string &label) override;

protected:
    void setCustomGeometry(const ::SharedBytes &vertices, const ::SharedBytes &indices, const ::Vec3D &origin, bool is3d);

    // High subdivision can use the mesh path even without elevation.
    // Setters that change the depth test decision must reset ready so setup selects the right program.
    bool usesDepthTest() const { return is3d && terrain.enabled(); }

    void computeGeometry(bool texCoordsOnly);

    void updateCustomTextureCoords();

    void prepareGlData(int program, OpenGlContext &context);

    void prepareTextureCoordsGlData(int program);

    void removeGlBuffers();

    void removeTextureCoordsGlBuffers();

    virtual void prepareTextureDraw(int mProgram);

    std::shared_ptr<BaseShaderProgramOpenGl> shaderProgram;
    int program = 0;
    std::shared_ptr<RasterShaderOpenGl> depthFreeRasterShader;

    bool glDataBuffersGenerated = false;
    bool texCoordBufferGenerated = false;
    int mMatrixHandle;
    int originOffsetHandle;
    int positionHandle;
    GLuint vao;
    GLuint vertexBuffer;
    std::vector<GLfloat> vertices;
    int textureUniformHandle;
    int textureCoordinateHandle;
    GLuint textureCoordsBuffer;
    std::vector<GLfloat> textureCoords;
    std::vector<GLfloat> unscaledTextureCoords;
    GLuint privateIndexBuffer = 0;
    GLsizei indexCount = 0;
    std::vector<GLushort> customIndices;
    Vec3D quadOrigin = Vec3D(0.0, 0.0, 0.0);

    TerrainMeshOpenGl terrain;
    bool is3d = false;
    bool webMercator = false;
    int32_t subdivisionFactor = 0;

    TextureAttachment textureAttachment;
    TextureAttachment lookupTextureAttachment;
    int lookupTextureUniformHandle = -1;
    std::optional<TextureFilterType> textureFilterType = std::nullopt;

    bool usesTextureCoords = false;
    bool usesCustomGeometry = false;

    Quad3dD frame = Quad3dD(Vec3D(0.0, 0.0, 0.0), Vec3D(0.0, 0.0, 0.0), Vec3D(0.0, 0.0, 0.0), Vec3D(0.0, 0.0, 0.0));
    RectD textureCoordinates = RectD(0.0, 0.0, 0.0, 0.0);

    bool ready = false;
    bool textureCoordsReady = false;
    std::recursive_mutex dataMutex;

    bool isMaskInversed = false;
};
