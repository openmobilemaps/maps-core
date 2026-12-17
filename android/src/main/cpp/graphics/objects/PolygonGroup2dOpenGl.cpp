/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonGroup2dOpenGl.h"
#include "ColorPolygonGroup2dShaderOpenGl.h"
#include "TessellationSettings.h"
#include "TextureHolderInterface.h"
#include <cmath>
#include <cstring>

PolygonGroup2dOpenGl::PolygonGroup2dOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader)
    : shaderProgram(shader) {
    const auto polygonGroupShader = std::dynamic_pointer_cast<ColorPolygonGroup2dShaderOpenGl>(shader);
    useTessellation = polygonGroupShader && polygonGroupShader->usesHardwareTessellation();
}

std::shared_ptr<GraphicsObjectInterface> PolygonGroup2dOpenGl::asGraphicsObject() { return shared_from_this(); }

std::shared_ptr<MaskingObjectInterface> PolygonGroup2dOpenGl::asMaskingObject() { return shared_from_this(); }

bool PolygonGroup2dOpenGl::isReady() { return ready; }

std::shared_ptr<IndexedGeometryInterface> PolygonGroup2dOpenGl::getGeometry() {
    std::lock_guard lock(dataMutex);
    return geometry;
}

void PolygonGroup2dOpenGl::setGeometry(const std::shared_ptr<IndexedGeometryInterface> &value) {
    auto shared = std::dynamic_pointer_cast<IndexedGeometryOpenGl>(value);
    if (!shared || (shared->kind != IndexedGeometryOpenGl::Kind::Polygon)) throw std::invalid_argument("Incompatible geometry");
    std::lock_guard lock(dataMutex);
    geometry = std::move(shared);
    polygonOrigin = geometry->origin;
    polygonIndicesSize = geometry->indexCount;
    ready = false;
    dataReady = true;
}

void PolygonGroup2dOpenGl::setVertices(const SharedBytes &vertices, const SharedBytes &indices, const Vec3D &origin) {
    setGeometry(std::make_shared<IndexedGeometryOpenGl>(vertices, indices, origin, IndexedGeometryOpenGl::Kind::Polygon));
}

void PolygonGroup2dOpenGl::setup(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::lock_guard setupLock(dataMutex);
    if (!geometry || geometry->indexCount == 0) {
        removeGlBuffers();
        ready = false;
        return;
    }

    if (ready || !dataReady)
        return;

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    programName = shaderProgram->getProgramName();
    program = openGlContext->getProgram(programName);
    if (program == 0) {
        shaderProgram->setupProgram(openGlContext);
        program = openGlContext->getProgram(programName);
    }

    glUseProgram(program);

    if (!glDataBuffersGenerated) {
        glGenVertexArrays(1, &vao);
    }
    glBindVertexArray(vao);

    positionHandle = glGetAttribLocation(program, "vPosition");
    styleIndexHandle = glGetAttribLocation(program, "vStyleIndex");

    if (boundGeometry != geometry) {
        if (boundGeometry) boundGeometry->release();
        geometry->acquire(openGlContext, clearOnPause);
        boundGeometry = geometry;
    }
    attribBuffer = geometry->vertexBuffer;
    indexBuffer = geometry->indexBuffer;
    glBindBuffer(GL_ARRAY_BUFFER, attribBuffer);

    size_t floatSize = sizeof(GLfloat);
    auto polygonShader = std::dynamic_pointer_cast<ColorPolygonGroup2dShaderOpenGl>(shaderProgram);
    const bool extruded = polygonShader && polygonShader->isExtruded();
    size_t stride = vertexStride(extruded);
    glEnableVertexAttribArray(positionHandle);
    glVertexAttribPointer(positionHandle, 3, GL_FLOAT, false, stride, nullptr);
    glEnableVertexAttribArray(styleIndexHandle);
    glVertexAttribPointer(styleIndexHandle, 1, GL_FLOAT, false, stride, (float *)(3 * floatSize));

    if (extruded) {
        const char *attributes[] = {"vNormalLevel", "vInsetDrop", "vAnchorUp"};
        for (int i = 0; i < 3; ++i) {
            auto handle = glGetAttribLocation(program, attributes[i]);
            if (handle < 0) continue;
            glEnableVertexAttribArray(handle);
            glVertexAttribPointer(handle, 4, GL_FLOAT, false, stride, reinterpret_cast<void *>((i + 1) * 4 * floatSize));
        }
    }

    setupAdditionalAttributes();
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);

    glBindVertexArray(0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "uOriginOffset");
    discardTransparentHandle = glGetUniformLocation(program, "uDiscardTransparent");
    scaleFactorHandle = glGetUniformLocation(program, "scaleFactors");

    tileOriginHandle = glGetUniformLocation(program, "uTileOrigin");

    if (const auto &glShader = std::static_pointer_cast<BaseShaderProgramOpenGl>(shaderProgram)) {
        glShader->setupGlObjects(openGlContext);
    }

    ready = true;
    glDataBuffersGenerated = true;
}

void PolygonGroup2dOpenGl::pause() {
    if (!clearOnPause) return;
    std::lock_guard lock(dataMutex);
    auto retainedGeometry = geometry;
    clear();
    geometry = std::move(retainedGeometry);
    dataReady = geometry != nullptr;
}

void PolygonGroup2dOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (glDataBuffersGenerated) {
        removeGlBuffers();
        if (const auto &glShader = std::static_pointer_cast<BaseShaderProgramOpenGl>(shaderProgram)) {
            glShader->clearGlObjects();
        }
        ready = false;
    }
    geometry.reset();
    dataReady = false;
}

void PolygonGroup2dOpenGl::removeGlBuffers() {
    if (glDataBuffersGenerated) {
        if (boundGeometry) boundGeometry->release();
        boundGeometry.reset();
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
}

void PolygonGroup2dOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

void PolygonGroup2dOpenGl::setTerrainDisplacement(bool enabled, float heightOffset) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrainDisplacementEnabled = enabled;
    terrainDisplacementOffset = heightOffset;
}

void PolygonGroup2dOpenGl::renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context,
                                        const RenderPassConfig &renderPass,
                                        int64_t vpMatrix,
                                        int64_t mMatrix,
                                        const ::Vec3D &origin,
                                        double screenPixelAsRealMeterFactor,
                                        bool isScreenSpaceCoords) {
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    render(context, renderPass, vpMatrix, mMatrix, origin, false, screenPixelAsRealMeterFactor, isScreenSpaceCoords);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void PolygonGroup2dOpenGl::render(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                                  int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin,
                                  bool isMasked, double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    disableDepthTest();

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || !shaderProgram->isRenderable())
        return;

    const auto polygonShader = std::dynamic_pointer_cast<ColorPolygonGroup2dShaderOpenGl>(shaderProgram);
    const bool extruded = polygonShader && polygonShader->isExtruded();
    const bool hasElevation = terrainDisplacementEnabled;
    if (hasElevation || extruded) {
        enableElevationDepthTest();
        glDepthMask(extruded ? GL_TRUE : GL_FALSE);
    }

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    glUseProgram(program);
    glUniform1i(discardTransparentHandle, isMasked && renderPass.stencilWriteMask != 0);
    glBindVertexArray(vao);

    if(shaderProgram->usesModelMatrix()) {
        glUniformMatrix4fv(mMatrixHandle, 1, false, (GLfloat *) mMatrix);
    }

    glUniform4f(originOffsetHandle, polygonOrigin.x - origin.x, polygonOrigin.y - origin.y, polygonOrigin.z - origin.z, 0.0);
    glUniform4f(tileOriginHandle, polygonOrigin.x, polygonOrigin.y, polygonOrigin.z, 0.0);

    if (scaleFactorHandle >= 0) {
        const double scaleFactorY = std::pow(2.0, ceil(log2(screenPixelAsRealMeterFactor)));
        glUniform2f(scaleFactorHandle, screenPixelAsRealMeterFactor, scaleFactorY);
        shaderProgram->setPatternTileOrigin(polygonOrigin, scaleFactorY);
    }

    openGlContext->bindTerrainField(program, terrainDisplacementEnabled, terrainDisplacementOffset);

    bindAdditionalTextures();
    shaderProgram->setDrapedDepthToleranceMeters(hasElevation && !extruded ? drapedDepthToleranceMeters : 0.0f);
    shaderProgram->preRender(context, isScreenSpaceCoords);

    GLenum drawMode = GL_TRIANGLES;
#if HARDWARE_TESSELLATION_SUPPORTED
    if (useTessellation) {
        glPatchParameteri(GL_PATCH_VERTICES, 3);
        drawMode = GL_PATCHES;
    }
#endif
    glDrawElements(drawMode, polygonIndicesSize, GL_UNSIGNED_SHORT, nullptr);

    if (hasElevation || extruded) {
        disableDepthTest();
    }

    glBindVertexArray(0);

    glDisable(GL_BLEND);
}

void PolygonGroup2dOpenGl::setDebugLabel(const std::string &label) {
    // not used
}
