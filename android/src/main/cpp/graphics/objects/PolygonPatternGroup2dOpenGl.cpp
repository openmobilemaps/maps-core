/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonPatternGroup2dOpenGl.h"
#include "PolygonPatternGroup2dShaderOpenGl.h"
#include "Logger.h"
#include "OpenGlHelper.h"
#include "TextureHolderInterface.h"
#include <algorithm>
#include <cmath>
#include <cstring>

PolygonPatternGroup2dOpenGl::PolygonPatternGroup2dOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader)
    : shaderProgram(shader) {
    const auto patternShader = std::dynamic_pointer_cast<PolygonPatternGroup2dShaderOpenGl>(shader);
    isUnitSphere = patternShader && patternShader->isUnitSphere();
}

bool PolygonPatternGroup2dOpenGl::isReady() { return ready && textureAttachment.isAttached() && !buffersNotReady; }

std::shared_ptr<GraphicsObjectInterface> PolygonPatternGroup2dOpenGl::asGraphicsObject() { return shared_from_this(); }

void PolygonPatternGroup2dOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

std::shared_ptr<IndexedGeometryInterface> PolygonPatternGroup2dOpenGl::getGeometry() {
    std::lock_guard lock(dataMutex);
    return geometry;
}

void PolygonPatternGroup2dOpenGl::setGeometry(const std::shared_ptr<IndexedGeometryInterface> &value) {
    auto shared = std::dynamic_pointer_cast<IndexedGeometryOpenGl>(value);
    if (!shared || (shared->kind != IndexedGeometryOpenGl::Kind::PolygonPattern)) throw std::invalid_argument("Incompatible geometry");
    std::lock_guard lock(dataMutex);
    geometry = std::move(shared);
    polygonOrigin = geometry->origin;
    geometryIndexCount = geometry->indexCount;
    ready = false;
    dataReady = true;
}

void PolygonPatternGroup2dOpenGl::setVertices(const SharedBytes &vertices, const SharedBytes &indices, const Vec3D &origin) {
    setGeometry(std::make_shared<IndexedGeometryOpenGl>(vertices, indices, origin, IndexedGeometryOpenGl::Kind::PolygonPattern));
}

void PolygonPatternGroup2dOpenGl::setup(const std::shared_ptr<::RenderingContextInterface> &context) {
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

    prepareGlData(program, openGlContext);

    ready = true;
}

void PolygonPatternGroup2dOpenGl::prepareGlData(int program, const std::shared_ptr<OpenGlContext> &openGlContext) {
    glUseProgram(program);

    if (!glDataBuffersGenerated) {
        glGenVertexArrays(1, &vao);
    }
    glBindVertexArray(vao);

    positionHandle = glGetAttribLocation(program, "vPosition");
    styleIndexHandle = glGetAttribLocation(program, "vStyleIndex");
    patternPositionHandle = glGetAttribLocation(program, "vPatternPosition");
    if (boundGeometry != geometry) {
        if (boundGeometry) boundGeometry->release();
        geometry->acquire(openGlContext, clearOnPause);
        boundGeometry = geometry;
    }
    vertexBuffer = geometry->vertexBuffer;
    indexBuffer = geometry->indexBuffer;
    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);

    // enable vPosition attribs
    size_t floatSize = sizeof(GLfloat);
    size_t stride = 6 * floatSize;
    glEnableVertexAttribArray(positionHandle);
    glEnableVertexAttribArray(styleIndexHandle);
    glEnableVertexAttribArray(patternPositionHandle);
    glVertexAttribPointer(positionHandle, 3, GL_FLOAT, false, stride, nullptr);
    glVertexAttribPointer(styleIndexHandle, 1, GL_FLOAT, false, stride, (float *)(3 * floatSize));
    glVertexAttribPointer(patternPositionHandle, 2, GL_FLOAT, false, stride, (float *)(4 * floatSize));

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);

    glBindVertexArray(0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "uOriginOffset");
    discardTransparentHandle = glGetUniformLocation(program, "uDiscardTransparent");
    tileOriginHandle = glGetUniformLocation(program, "uTileOrigin");

    glDataBuffersGenerated = true;
}

void PolygonPatternGroup2dOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (glDataBuffersGenerated) {
        removeGlBuffers();
    }
    textureAttachment.clear();
    ready = false;
    geometry.reset();
    dataReady = false;
}

void PolygonPatternGroup2dOpenGl::pause() {
    if (!clearOnPause) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (glDataBuffersGenerated) {
        removeGlBuffers();
    }
    textureAttachment.detach();
    ready = false;
}

void PolygonPatternGroup2dOpenGl::resume(const std::shared_ptr<::RenderingContextInterface> &context) {
    if (!clearOnPause) {
        return;
    }
    textureAttachment.attach();
    setup(context);
}

void PolygonPatternGroup2dOpenGl::removeGlBuffers() {
    if (glDataBuffersGenerated) {
        if (boundGeometry) boundGeometry->release();
        boundGeometry.reset();
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
}

void PolygonPatternGroup2dOpenGl::loadTexture(const std::shared_ptr<::RenderingContextInterface> &context,
                               const std::shared_ptr<TextureHolderInterface> &textureHolder) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureAttachment.attach(textureHolder);
}

void PolygonPatternGroup2dOpenGl::removeTexture() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureAttachment.clear();
}

void PolygonPatternGroup2dOpenGl::renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                                               int64_t vpMatrix, int64_t mMatrix, const ::Vec3D & origin,
                                               double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    render(context, renderPass, vpMatrix, mMatrix, origin, false, screenPixelAsRealMeterFactor, isScreenSpaceCoords);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void
PolygonPatternGroup2dOpenGl::render(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                                    int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin,
                                    bool isMasked, double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    disableDepthTest();

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || buffersNotReady || !textureAttachment.isAttached() || !shaderProgram->isRenderable()) {
        return;
    }

    const bool hasElevation = terrainDisplacementEnabled;
    if (hasElevation) {
        enableElevationDepthTest();
    }

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    glUseProgram(program);
    glUniform1i(discardTransparentHandle, isMasked && renderPass.stencilWriteMask != 0);
    glBindVertexArray(vao);

    prepareTextureDraw(program);

    auto textureFactorHandle = glGetUniformLocation(program, "uTextureFactor");
    glUniform2f(textureFactorHandle, textureAttachment.widthFactor(), textureAttachment.heightFactor());

    auto scalingFactorHandle = glGetUniformLocation(program, "uScalingFactor");
    glUniform2f(scalingFactorHandle, scalingFactor.x, scalingFactor.y);

    auto patternOriginHandle = glGetUniformLocation(program, "uPatternOrigin");
    if (patternOriginHandle >= 0 &&
        textureCoordinates.size() >= (size_t) sizeTextureCoordinatesValuesArray) {
        std::vector<GLfloat> patternOrigins(3 * maxNumStyles, 0.0f);
        double patternOriginX = polygonOrigin.x;
        double patternOriginY = polygonOrigin.y;
        if (isUnitSphere) {
            patternOriginX = std::atan2(polygonOrigin.z, -polygonOrigin.x);
            if (patternOriginX > 0.0) patternOriginX -= 2.0 * M_PI;
            patternOriginY = std::atanh(std::clamp(polygonOrigin.y, -1.0 + 1e-12, 1.0 - 1e-12));
        }
        const double scaleX = (double) scalingFactor.x;
        const double scaleY = (double) scalingFactor.y;
        for (int i = 0; i < maxNumStyles; i++) {
            const float combined = textureCoordinates[5 * i + 4];
            if (combined <= 0.0f) {
                continue;
            }
            const double pixelSizeX = (double) std::fmod(combined, 65536.0f);
            const double pixelSizeY = (double) std::floor(combined / 65536.0f);
            const double periodX = pixelSizeX * scaleX;
            const double periodY = pixelSizeY * scaleY;
            if (periodX > 0.0) {
                patternOrigins[3 * i] = (GLfloat) (patternOriginX - std::floor(patternOriginX / (2.0 * periodX)) * (2.0 * periodX));
                // Mercator Y becomes texture U in the east/west projection: reduce by width, not height.
                patternOrigins[3 * i + 2] = (GLfloat) (patternOriginY - std::floor(patternOriginY / (2.0 * periodX)) * (2.0 * periodX));
            }
            if (periodY > 0.0) {
                patternOrigins[3 * i + 1] = (GLfloat) (patternOriginY - std::floor(patternOriginY / (2.0 * periodY)) * (2.0 * periodY));
            }
        }
        glUniform3fv(patternOriginHandle, maxNumStyles, patternOrigins.data());
    }

    auto screenPixelAsRealMeterFactorHandle = glGetUniformLocation(program, "uScreenPixelAsRealMeterFactor");
    if (screenPixelAsRealMeterFactorHandle >= 0) {
        glUniform1f(screenPixelAsRealMeterFactorHandle, screenPixelAsRealMeterFactor);
    }

    int textureCoordinatesHandle = glGetUniformLocation(program, "textureCoordinates");
    glUniform1fv(textureCoordinatesHandle, sizeTextureCoordinatesValuesArray, &textureCoordinates[0]);
    int opacitiesHandle = glGetUniformLocation(program, "opacities");
    glUniform1fv(opacitiesHandle, sizeOpacitiesValuesArray, &opacities[0]);

    openGlContext->bindTerrainField(program, terrainDisplacementEnabled, terrainDisplacementOffset);

    shaderProgram->setDrapedDepthToleranceMeters(hasElevation ? drapedDepthToleranceMeters : 0.0f);
    shaderProgram->preRender(context, isScreenSpaceCoords);

    if(shaderProgram->usesModelMatrix()) {
        glUniformMatrix4fv(mMatrixHandle, 1, false, (GLfloat *) mMatrix);
    }

    glUniform4f(originOffsetHandle, polygonOrigin.x - origin.x, polygonOrigin.y - origin.y, polygonOrigin.z - origin.z, 0.0);
    glUniform4f(tileOriginHandle, polygonOrigin.x, polygonOrigin.y, polygonOrigin.z, 0.0);

    glDrawElements(GL_TRIANGLES, geometryIndexCount, GL_UNSIGNED_SHORT, nullptr);

    if (hasElevation) {
        disableDepthTest();
    }

    glBindVertexArray(0);

    glDisable(GL_BLEND);
}

void PolygonPatternGroup2dOpenGl::prepareTextureDraw(int program) {
    if (!textureAttachment.isAttached()) {
        return;
    }

    // Set the active texture unit to texture unit 0.
    glActiveTexture(GL_TEXTURE0);

    // Bind the texture to this unit.
    glBindTexture(GL_TEXTURE_2D, textureAttachment.texture());

    // Disable mipmap filtering -- mipmap is used for icons (which are in same
    // texture atlas) but leads very visible texture bleeding on borders of
    // patterns here
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    // Tell the texture uniform sampler to use this texture in the shader by binding to texture unit 0.
    int textureUniformHandle = glGetUniformLocation(program, "uTextureSampler");
    glUniform1i(textureUniformHandle, 0);
}

void PolygonPatternGroup2dOpenGl::setTerrainDisplacement(bool enabled, float heightOffset) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrainDisplacementEnabled = enabled;
    terrainDisplacementOffset = heightOffset;
}

void PolygonPatternGroup2dOpenGl::setScalingFactor(float factor) {
    this->scalingFactor.x = factor;
    this->scalingFactor.y = factor;
}

void PolygonPatternGroup2dOpenGl::setScalingFactors(const ::Vec2F & factor) {
    this->scalingFactor = factor;
}

void PolygonPatternGroup2dOpenGl::setOpacities(const SharedBytes &values) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (values.elementCount == 0) {
        return;
    }
    this->opacities.resize(sizeOpacitiesValuesArray, 0.0);
    std::memcpy(this->opacities.data(), (void *)values.address, values.elementCount * values.bytesPerElement);
    buffersNotReady &= ~(1);
}

void PolygonPatternGroup2dOpenGl::setTextureCoordinates(const SharedBytes &textureCoordinates) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (textureCoordinates.elementCount == 0) {
        return;
    }
    this->textureCoordinates.resize(sizeTextureCoordinatesValuesArray, 0.0);
    std::memcpy(this->textureCoordinates.data(), (void *)textureCoordinates.address, textureCoordinates.elementCount * textureCoordinates.bytesPerElement);
    buffersNotReady &= ~(1 << 1);
}

void PolygonPatternGroup2dOpenGl::setDebugLabel(const std::string &label) {
    // not used
}
