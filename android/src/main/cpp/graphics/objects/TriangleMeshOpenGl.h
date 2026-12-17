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
#include "GraphicsObjectInterface.h"
#include "OpenGlContext.h"
#include "ShaderProgramInterface.h"
#include "TextureAttachment.h"
#include "TriangleMeshInterface.h"
#include "TriangleMeshTextureKind.h"
#include "Vec3D.h"
#include "opengl_wrapper.h"
#include "BaseShaderProgramOpenGl.h"
#include <mutex>
#include <vector>

class TriangleMeshOpenGl : public BaseGraphicsObjectOpenGl,
                           public TriangleMeshInterface,
                           public std::enable_shared_from_this<TriangleMeshOpenGl> {
  public:
    TriangleMeshOpenGl(const std::shared_ptr<BaseShaderProgramOpenGl> &shader);

    bool isReady() override;
    void setup(const std::shared_ptr<RenderingContextInterface> &context) override;
    void clear() override;
    void pause() override;
    void render(const std::shared_ptr<RenderingContextInterface> &context, const RenderPassConfig &renderPass, int64_t vpMatrix,
                int64_t mMatrix, const Vec3D &origin, bool isMasked, double screenPixelAsRealMeterFactor,
                bool isScreenSpaceCoords) override;
    void setVertices(const SharedBytes &vertices, const SharedBytes &indices, const Vec3D &origin) override;
    void setOrigin(const Vec3D &origin) override;
    void loadTexture(const std::shared_ptr<RenderingContextInterface> &context,
                     const std::shared_ptr<TextureHolderInterface> &textureHolder) override;
    void loadTextureMap(const std::shared_ptr<RenderingContextInterface> &context, TriangleMeshTextureKind kind,
                        const std::shared_ptr<TextureHolderInterface> &textureHolder) override;
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override;
    void setIsInverseMasked(bool inversed) override;
    void setDebugLabel(const std::string &label) override;

  private:
    void prepareGlData(int program);
    void removeGlBuffers();
    void ensureFallbackTextures();
    void bindMeshTextures();

    static constexpr int kTextureSlotCount = 2;

    std::shared_ptr<BaseShaderProgramOpenGl> shaderProgram;
    std::string programName;
    int program = 0;
    int mMatrixHandle = -1;
    int originOffsetHandle = -1;
    int outputLogDepthHandle = -1;
    int positionHandle = -1;
    int normalHandle = -1;
    int materialColorHandle = -1;
    int textureUniformHandles[kTextureSlotCount] = {-1, -1};
    GLuint vao = 0;
    GLuint vertexBuffer = 0;
    GLuint indexBuffer = 0;
    std::vector<GLfloat> vertices;
    std::vector<GLuint> indices;
    TextureAttachment textureAttachments[kTextureSlotCount];
    GLuint fallbackTextures[kTextureSlotCount] = {0, 0};
    bool fallbackTexturesGenerated = false;
    Vec3D meshOrigin = Vec3D(0.0, 0.0, 0.0);
    bool glDataBuffersGenerated = false;
    bool dataReady = false;
    bool ready = false;
    bool buffersDirty = false;
    std::recursive_mutex dataMutex;
    bool isMaskInversed = false;
};
