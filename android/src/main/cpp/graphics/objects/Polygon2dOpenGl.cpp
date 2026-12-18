/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Polygon2dOpenGl.h"
#include "ColorShaderOpenGl.h"
#include "OpenGlHelper.h"
#include <cstring>

namespace {
constexpr GLsizei positionStride = 3 * sizeof(GLfloat);
constexpr GLsizei positionWithClipWStride = 4 * sizeof(GLfloat);
}

Polygon2dOpenGl::Polygon2dOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader)
    : shaderProgram(shader) {}

std::shared_ptr<GraphicsObjectInterface> Polygon2dOpenGl::asGraphicsObject() { return shared_from_this(); }

std::shared_ptr<MaskingObjectInterface> Polygon2dOpenGl::asMaskingObject() { return shared_from_this(); }

bool Polygon2dOpenGl::isReady() { return ready; }

void Polygon2dOpenGl::setSubdivisionFactor(int32_t factor) {}

void Polygon2dOpenGl::setScreenSpaceDepthTestEnabled(bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    screenSpaceDepthTestEnabled = enabled;
}

void Polygon2dOpenGl::setVertices(const ::SharedBytes & vertices_, const ::SharedBytes & indices_, const ::Vec3D & origin, bool is3d) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    ready = false;
    dataReady = false;

    if (vertices_.bytesPerElement == sizeof(GLfloat)) {
        vertexStride = positionStride;
    } else if (vertices_.bytesPerElement == positionWithClipWStride) {
        vertexStride = positionWithClipWStride;
    } else {
        return;
    }

    indices.resize(indices_.elementCount);
    const auto vertexByteCount = static_cast<size_t>(vertices_.elementCount) * vertices_.bytesPerElement;
    vertices.resize(vertexByteCount / sizeof(GLfloat));
    polygonOrigin = origin;

    if (indices_.elementCount > 0) {
        std::memcpy(indices.data(), (void *)indices_.address, indices_.elementCount * indices_.bytesPerElement);
    }

    if (vertices_.elementCount > 0) {
        std::memcpy(vertices.data(), (void *)vertices_.address, vertexByteCount);
    }

    dataReady = true;
}

void Polygon2dOpenGl::setup(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (ready || !dataReady) {
        return;
    }

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    programName = shaderProgram->getProgramName();
    program = openGlContext->getProgram(programName);
    if (program == 0) {
        shaderProgram->setupProgram(openGlContext);
        program = openGlContext->getProgram(programName);
    }

    prepareGlData(program);
    ready = true;
}

void Polygon2dOpenGl::prepareGlData(int program) {
    glUseProgram(program);

    if (!glDataBuffersGenerated) {
        glGenVertexArrays(1, &vao);
    }
    glBindVertexArray(vao);

    positionHandle = glGetAttribLocation(program, "vPosition");
    if (!glDataBuffersGenerated) {
        glGenBuffers(1, &vertexBuffer);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * vertices.size(), &vertices[0], GL_STATIC_DRAW);

    glEnableVertexAttribArray(positionHandle);
    glVertexAttribPointer(positionHandle, 3, GL_FLOAT, false, vertexStride, nullptr);

    if (positionHandle == ColorShaderOpenGl::positionAttributeLocation) {
        if (vertexStride == positionWithClipWStride) {
            glEnableVertexAttribArray(ColorShaderOpenGl::clipWAttributeLocation);
            glVertexAttribPointer(ColorShaderOpenGl::clipWAttributeLocation, 1, GL_FLOAT, false, vertexStride,
                                  reinterpret_cast<const void *>(positionStride));
        } else {
            glDisableVertexAttribArray(ColorShaderOpenGl::clipWAttributeLocation);
        }
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    if (!glDataBuffersGenerated) {
        glGenBuffers(1, &indexBuffer);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLushort) * indices.size(), &indices[0], GL_STATIC_DRAW);

    glBindVertexArray(0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "uOriginOffset");

    glDataBuffersGenerated = true;
}

void Polygon2dOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (ready) {
        removeGlBuffers();
        ready = false;
    }
}

void Polygon2dOpenGl::removeGlBuffers() {
    if (glDataBuffersGenerated) {
        glDeleteBuffers(1, &vertexBuffer);
        glDeleteBuffers(1, &indexBuffer);
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
}

void Polygon2dOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

void Polygon2dOpenGl::render(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                             int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin, bool isMasked,
                             double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    disableDepthTest();

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || !shaderProgram->isRenderable()) {
        return;
    }

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    const bool readsScreenDepth = screenSpaceDepthTestEnabled && isScreenSpaceCoords && !isMasked && !renderPass.isPassMasked;
    const GLuint externalDepthTexture = readsScreenDepth ? openGlContext->getExternalDepthTexture() : 0;
    const bool usesFramebufferDepth = readsScreenDepth && externalDepthTexture == 0;
    if (usesFramebufferDepth) {
        enableElevationDepthTest();
    }
    drawPolygon(openGlContext, mMatrix, origin, isScreenSpaceCoords, externalDepthTexture);
    if (usesFramebufferDepth) {
        disableDepthTest();
    }
}

void Polygon2dOpenGl::drawPolygon(const std::shared_ptr<::RenderingContextInterface> &context, int64_t mMatrix,
                                  const Vec3D &origin, bool isScreenSpaceCoords, GLuint externalDepthTexture) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    auto *externalDepthShader = externalDepthTexture ? dynamic_cast<ColorShaderOpenGl *>(shaderProgram.get()) : nullptr;
    if (externalDepthTexture != 0 && (!externalDepthShader || vertexStride != positionWithClipWStride ||
                                      positionHandle != ColorShaderOpenGl::positionAttributeLocation)) {
        return;
    }

    glBindVertexArray(vao);
    GLint drawProgram = program;
    if (externalDepthShader) {
        drawProgram = externalDepthShader->useExternalDepthProgram(context, externalDepthTexture);
    } else {
        glUseProgram(drawProgram);
        shaderProgram->preRender(context, isScreenSpaceCoords);
    }

    if (shaderProgram->usesModelMatrix()) {
        const GLint modelMatrix = externalDepthShader ? glGetUniformLocation(drawProgram, "umMatrix") : mMatrixHandle;
        glUniformMatrix4fv(modelMatrix, 1, false, (GLfloat *) mMatrix);
    }

    const GLint originOffset = externalDepthShader ? glGetUniformLocation(drawProgram, "uOriginOffset") : originOffsetHandle;
    glUniform4f(originOffset, polygonOrigin.x - origin.x, polygonOrigin.y - origin.y, polygonOrigin.z - origin.z, 0.0);

    // Draw the triangle
    glDrawElements(GL_TRIANGLES, (unsigned short)indices.size(), GL_UNSIGNED_SHORT, nullptr);

    glBindVertexArray(0);

    glDisable(GL_BLEND);
}

void Polygon2dOpenGl::renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context,
                                   const ::RenderPassConfig &renderPass, int64_t vpMatrix, int64_t mMatrix,
                                   const ::Vec3D &origin, double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    disableDepthTest();

    if (!ready) {
        return;
    }

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);

    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    drawPolygon(openGlContext, mMatrix, origin, isScreenSpaceCoords);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void Polygon2dOpenGl::setDebugLabel(const std::string &label) {
    // not used
}
