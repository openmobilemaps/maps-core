/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TriangleMeshOpenGl.h"
#include "TextureHolderInterface.h"
#include <cstring>

TriangleMeshOpenGl::TriangleMeshOpenGl(const std::shared_ptr<BaseShaderProgramOpenGl> &shader)
    : shaderProgram(shader) {}

std::shared_ptr<GraphicsObjectInterface> TriangleMeshOpenGl::asGraphicsObject() { return shared_from_this(); }

bool TriangleMeshOpenGl::isReady() { return ready; }

void TriangleMeshOpenGl::setVertices(const SharedBytes &vertices_, const SharedBytes &indices_, const Vec3D &origin) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    meshOrigin = origin;
    indices.resize(indices_.elementCount);
    vertices.resize(vertices_.elementCount);
    if (indices_.elementCount > 0) {
        std::memcpy(indices.data(), reinterpret_cast<void *>(indices_.address),
                    static_cast<size_t>(indices_.elementCount) * indices_.bytesPerElement);
    }
    if (vertices_.elementCount > 0) {
        std::memcpy(vertices.data(), reinterpret_cast<void *>(vertices_.address),
                    static_cast<size_t>(vertices_.elementCount) * vertices_.bytesPerElement);
    }
    dataReady = true;
    if (glDataBuffersGenerated) {
        buffersDirty = true;
    } else {
        ready = false;
    }
}

void TriangleMeshOpenGl::setOrigin(const Vec3D &origin) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    meshOrigin = origin;
}

void TriangleMeshOpenGl::loadTexture(const std::shared_ptr<RenderingContextInterface> &context,
                                     const std::shared_ptr<TextureHolderInterface> &textureHolder) {
    loadTextureMap(context, TriangleMeshTextureKind::BASE_COLOR, textureHolder);
}

void TriangleMeshOpenGl::loadTextureMap(const std::shared_ptr<RenderingContextInterface> &, TriangleMeshTextureKind kind,
                                        const std::shared_ptr<TextureHolderInterface> &textureHolder) {
    const int slot = static_cast<int>(kind);
    if (slot < 0 || slot >= kTextureSlotCount) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureAttachments[slot].attach(textureHolder);
}

void TriangleMeshOpenGl::setup(const std::shared_ptr<RenderingContextInterface> &context) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (ready || !dataReady) {
        return;
    }
    auto openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    programName = shaderProgram->getProgramName();
    program = openGlContext->getProgram(programName);
    if (program == 0) {
        shaderProgram->setupProgram(openGlContext);
        program = openGlContext->getProgram(programName);
    }
    prepareGlData(program);
    ready = true;
}

void TriangleMeshOpenGl::prepareGlData(int program) {
    glUseProgram(program);
    if (!glDataBuffersGenerated) {
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vertexBuffer);
        glGenBuffers(1, &indexBuffer);
        glDataBuffersGenerated = true;
    }
    glBindVertexArray(vao);

    positionHandle = glGetAttribLocation(program, "vPosition");
    normalHandle = glGetAttribLocation(program, "vNormal");
    materialColorHandle = glGetAttribLocation(program, "vMaterialColor");
    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLfloat) * vertices.size()), vertices.data(), GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(positionHandle);
    glVertexAttribPointer(positionHandle, 4, GL_FLOAT, false, sizeof(GLfloat) * 12, nullptr);
    glEnableVertexAttribArray(normalHandle);
    glVertexAttribPointer(normalHandle, 4, GL_FLOAT, false, sizeof(GLfloat) * 12, reinterpret_cast<void *>(sizeof(GLfloat) * 4));
    glEnableVertexAttribArray(materialColorHandle);
    glVertexAttribPointer(materialColorHandle, 4, GL_FLOAT, false, sizeof(GLfloat) * 12,
                          reinterpret_cast<void *>(sizeof(GLfloat) * 8));
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLuint) * indices.size()), indices.data(), GL_DYNAMIC_DRAW);

    glBindVertexArray(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    buffersDirty = false;

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "uOriginOffset");
    outputLogDepthHandle = glGetUniformLocation(program, "uOutputLogDepth");
    const char *samplerNames[kTextureSlotCount] = {"baseColorMap", "normalMap"};
    for (int i = 0; i < kTextureSlotCount; ++i) {
        textureUniformHandles[i] = glGetUniformLocation(program, samplerNames[i]);
        textureAttachments[i].attach();
    }
    ensureFallbackTextures();
}

void TriangleMeshOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    removeGlBuffers();
    for (auto &attachment : textureAttachments) {
        attachment.clear();
    }
    ready = false;
}

void TriangleMeshOpenGl::pause() {
    if (!clearOnPause) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    removeGlBuffers();
    for (auto &attachment : textureAttachments) {
        attachment.detach();
    }
    ready = false;
}

void TriangleMeshOpenGl::removeGlBuffers() {
    if (glDataBuffersGenerated) {
        glDeleteBuffers(1, &vertexBuffer);
        glDeleteBuffers(1, &indexBuffer);
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
    if (fallbackTexturesGenerated) {
        glDeleteTextures(kTextureSlotCount, fallbackTextures);
        fallbackTexturesGenerated = false;
        for (int i = 0; i < kTextureSlotCount; ++i) {
            fallbackTextures[i] = 0;
        }
    }
}

void TriangleMeshOpenGl::ensureFallbackTextures() {
    if (fallbackTexturesGenerated) {
        return;
    }
    const uint8_t pixels[kTextureSlotCount][4] = {
        {255, 255, 255, 255},
        {128, 128, 255, 255},
    };
    glGenTextures(kTextureSlotCount, fallbackTextures);
    for (int i = 0; i < kTextureSlotCount; ++i) {
        glBindTexture(GL_TEXTURE_2D, fallbackTextures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels[i]);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    fallbackTexturesGenerated = true;
}

void TriangleMeshOpenGl::bindMeshTextures() {
    ensureFallbackTextures();
    for (int i = 0; i < kTextureSlotCount; ++i) {
        textureAttachments[i].attach();
        glActiveTexture(GL_TEXTURE0 + i);
        const GLuint tex = textureAttachments[i].isAttached() ? textureAttachments[i].texture() : fallbackTextures[i];
        glBindTexture(GL_TEXTURE_2D, tex);
        glUniform1i(textureUniformHandles[i], i);
    }
    glActiveTexture(GL_TEXTURE0);
}

void TriangleMeshOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

void TriangleMeshOpenGl::render(const std::shared_ptr<RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                                int64_t vpMatrix, int64_t mMatrix, const Vec3D &origin, bool isMasked,
                                double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    enableDepthTest();
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || indices.empty()) {
        return;
    }

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    if (buffersDirty && glDataBuffersGenerated) {
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLfloat) * vertices.size()), nullptr, GL_DYNAMIC_DRAW);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLfloat) * vertices.size()), vertices.data(), GL_DYNAMIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLuint) * indices.size()), nullptr, GL_DYNAMIC_DRAW);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(GLuint) * indices.size()), indices.data(),
                     GL_DYNAMIC_DRAW);
        buffersDirty = false;
    }

    glUseProgram(program);
    glBindVertexArray(vao);
    shaderProgram->preRender(context, isScreenSpaceCoords);
    if (shaderProgram->usesModelMatrix()) {
        glUniformMatrix4fv(mMatrixHandle, 1, false, reinterpret_cast<GLfloat *>(mMatrix));
    }
    glUniform4f(originOffsetHandle, static_cast<float>(meshOrigin.x - origin.x), static_cast<float>(meshOrigin.y - origin.y),
                static_cast<float>(meshOrigin.z - origin.z), 0.0f);
    bindMeshTextures();
    const GLboolean cullFaceEnabled = glIsEnabled(GL_CULL_FACE);
    GLint cullFaceMode = GL_BACK;
    glGetIntegerv(GL_CULL_FACE_MODE, &cullFaceMode);
    // Metal culls .front because its window Y reverses winding. GL_BACK keeps the same faces.
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    const bool isOffscreen = renderPass.renderTarget != nullptr;
    const bool isMainDepthOffscreenPass = isOffscreen && renderPass.renderPassIndex == 1;
    if (outputLogDepthHandle >= 0) {
        glUniform1f(outputLogDepthHandle, isMainDepthOffscreenPass ? 1.0f : 0.0f);
    }
    if (isMainDepthOffscreenPass) {
        glDisable(GL_BLEND);
    }
    // glPolygonOffset has no effect when gl_FragDepth is written explicitly (GLES spec).
    setElevationPolygonOffset(false, 0.0f, 0.0f);
    glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(indices.size()), GL_UNSIGNED_INT, nullptr);
    if (cullFaceEnabled) {
        glEnable(GL_CULL_FACE);
        glCullFace(static_cast<GLenum>(cullFaceMode));
    } else {
        glDisable(GL_CULL_FACE);
    }
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

void TriangleMeshOpenGl::setDebugLabel(const std::string &) {}
