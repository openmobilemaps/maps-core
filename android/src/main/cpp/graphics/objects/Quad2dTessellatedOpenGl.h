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
#include "TextureAttachment.h"
#include "opengl_wrapper.h"
#include <mutex>
#include <vector>

class RasterShaderOpenGl;

class Quad2dTessellatedOpenGl : public BaseGraphicsObjectOpenGl,
                                public MaskingObjectInterface,
                                public Quad2dInterface,
                                public std::enable_shared_from_this<Quad2dTessellatedOpenGl> {
  public:
    Quad2dTessellatedOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader, bool depthTestEnabled = false);

    ~Quad2dTessellatedOpenGl(){};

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
    void computeGeometry(bool texCoordsOnly);

	virtual void prepareGlData(int program);

	void prepareTextureCoordsGlData(int program);

	void removeGlBuffers();

	void removeTextureCoordsGlBuffers();

	virtual void prepareTextureDraw(int mProgram);

    // Called for both textured and color-only quads after the program is bound.
    virtual void prepareDraw(const std::shared_ptr<::RenderingContextInterface> &, int) { terrain.setDisplacementBound(0.0f); }

    // Texture unit for the lookup sprite; terrain field textures start at unit 4.
    virtual int getLookupTextureUnit() const { return 1; }

	std::shared_ptr<BaseShaderProgramOpenGl> shaderProgram;
    int program = 0;
    std::shared_ptr<RasterShaderOpenGl> depthFreeRasterShader;

    bool glDataBuffersGenerated = false;
    bool texCoordBufferGenerated = false;
    int mMatrixHandle;
    int originOffsetHandle;
    int subdivisionFactorHandle;
    int originHandle;
    int is3dHandle;
    int webMercatorHandle;
    int positionHandle;
    int frameCoordHandle;
    GLuint vao;
    GLuint vertexBuffer;
    std::vector<GLfloat> vertices;
    int textureUniformHandle;
    int textureCoordinateHandle;
    GLuint textureCoordsBuffer;
    std::vector<GLfloat> textureCoords;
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

    Quad3dD frame = Quad3dD(Vec3D(0.0, 0.0, 0.0), Vec3D(0.0, 0.0, 0.0), Vec3D(0.0, 0.0, 0.0), Vec3D(0.0, 0.0, 0.0));
    RectD textureCoordinates = RectD(0.0, 0.0, 0.0, 0.0);

    bool ready = false;
    bool textureCoordsReady = false;
    std::recursive_mutex dataMutex;

    bool isMaskInversed = false;

private:
    const bool depthTestEnabled;
};
