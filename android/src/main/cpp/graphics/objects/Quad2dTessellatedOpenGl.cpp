/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Quad2dTessellatedOpenGl.h"
#include "RasterShaderOpenGl.h"
#include <algorithm>
#include "TextureHolderInterface.h"
#include "TextureProjection.h"
#include "TrigonometryLUT.h"
#include "TextureFilterType.h"
#include <cmath>
#include "Logger.h"

Quad2dTessellatedOpenGl::Quad2dTessellatedOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader,
                                               bool depthTestEnabled)
    : shaderProgram(shader)
    , depthTestEnabled(depthTestEnabled) {}

bool Quad2dTessellatedOpenGl::isReady() { return ready && (!usesTextureCoords || textureAttachment.isAttached()); }

std::shared_ptr<GraphicsObjectInterface> Quad2dTessellatedOpenGl::asGraphicsObject() { return shared_from_this(); }

std::shared_ptr<MaskingObjectInterface> Quad2dTessellatedOpenGl::asMaskingObject() { return shared_from_this(); }

void Quad2dTessellatedOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (ready) {
        removeGlBuffers();
    }
    removeTextureCoordsGlBuffers();
    removeTexture();
    ready = false;
}

void Quad2dTessellatedOpenGl::pause() {
    if (!clearOnPause) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    removeGlBuffers();
    removeTextureCoordsGlBuffers();
    textureAttachment.detach();
    lookupTextureAttachment.detach();
    ready = false;
}

void Quad2dTessellatedOpenGl::resume(const std::shared_ptr<::RenderingContextInterface> &context) {
    if (!clearOnPause) {
        return;
    }
    textureAttachment.attach();
    lookupTextureAttachment.attach();
    setup(context);
}

void Quad2dTessellatedOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

void Quad2dTessellatedOpenGl::setFrame(const Quad3dD &frame, const RectD &textureCoordinates, const Vec3D &origin, bool is3d) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    ready = false;
    this->frame = frame;
    this->textureCoordinates = textureCoordinates;
    this->quadOrigin = origin;
    this->is3d = is3d;
    if (is3d) {
        std::vector<float> control;
        const Vec3D corners[] = {frame.topLeft, frame.topRight, frame.bottomLeft, frame.bottomRight};
        for (int i = 0; i < 4; ++i) {
            const auto &c = corners[i];
            double sinX, cosX, sinY, cosY;
            lut::sincos(c.x, sinX, cosX);
            lut::sincos(c.y, sinY, cosY);
            control.insert(control.end(), {float(sinY * cosX - origin.x), float(cosY - origin.y),
                float(-sinX * sinY - origin.z), 0, float(c.x), float(c.y),
                float(textureCoordinates.x + (i%2)*textureCoordinates.width),
                float(textureCoordinates.y+(i/2)*textureCoordinates.height),0,0,0,0});
        }
        terrain.setGeometry(djinni::DataRef(control.data(), control.size()*4), djinni::DataRef(0), origin, webMercator);
    }

}

void Quad2dTessellatedOpenGl::setTextureProjection(TextureProjection projection) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    webMercator = projection == TextureProjection::WEB_MERCATOR;
}

void Quad2dTessellatedOpenGl::setSubdivisionFactor(int32_t factor) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrain.setSubdivisionFactor(factor);
    factor = std::clamp(factor, 0, 5);
    if (factor != subdivisionFactor) {
        subdivisionFactor = factor;
    }
}

void Quad2dTessellatedOpenGl::setMinMagFilter(TextureFilterType filterType) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureFilterType = filterType;
}

void Quad2dTessellatedOpenGl::setup(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (ready) {
        return;
    }

    computeGeometry(false);

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    depthFreeRasterShader = !depthTestEnabled ? std::dynamic_pointer_cast<RasterShaderOpenGl>(shaderProgram) : nullptr;
    program = depthFreeRasterShader ? depthFreeRasterShader->getOrCreateDepthFreeProgram(openGlContext) : 0;
    if (program == 0) {
        depthFreeRasterShader.reset();
        const auto programName = shaderProgram->getProgramName();
        program = openGlContext->getProgram(programName);
        if (program == 0) {
            shaderProgram->setupProgram(openGlContext);
            program = openGlContext->getProgram(programName);
        }
    }
    if (program == 0) {
        return;
    }

    prepareGlData(program);
    prepareTextureCoordsGlData(program);

    ready = true;
}

void Quad2dTessellatedOpenGl::computeGeometry(bool texCoordsOnly) {
    // Data mutex covered by caller Quad2dTessellatedOpenGL::setup()
    if (!texCoordsOnly) {
        if (is3d) {
            vertices = {
                    // Position
                    (float) (1.0 * std::sin(frame.topLeft.y) * std::cos(frame.topLeft.x) - quadOrigin.x),
                    (float) (1.0 * cos(frame.topLeft.y) - quadOrigin.y),
                    (float) (-1.0 * std::sin(frame.topLeft.x) * std::sin(frame.topLeft.y) - quadOrigin.z),
                    // Frame Coord
                    (float) (frame.topLeft.x),
                    (float) (frame.topLeft.y),

                    // Position
                    (float) (1.0 * std::sin(frame.topRight.y) * std::cos(frame.topRight.x) - quadOrigin.x),
                    (float) (1.0 * cos(frame.topRight.y) - quadOrigin.y),
                    (float) (-1.0 * std::sin(frame.topRight.x) * std::sin(frame.topRight.y) - quadOrigin.z),
                    // Frame Coord
                    (float) (frame.topRight.x),
                    (float) (frame.topRight.y),

                    // Position
                    (float) (1.0 * std::sin(frame.bottomLeft.y) * std::cos(frame.bottomLeft.x) - quadOrigin.x),
                    (float) (1.0 * cos(frame.bottomLeft.y) - quadOrigin.y),
                    (float) (-1.0 * std::sin(frame.bottomLeft.x) * std::sin(frame.bottomLeft.y) - quadOrigin.z),
                    // Frame Coord
                    (float) (frame.bottomLeft.x),
                    (float) (frame.bottomLeft.y),

                    // Position
                    (float) (1.0 * std::sin(frame.bottomRight.y) * std::cos(frame.bottomRight.x) - quadOrigin.x),
                    (float) (1.0 * cos(frame.bottomRight.y) - quadOrigin.y),
                    (float) (-1.0 * std::sin(frame.bottomRight.x) * std::sin(frame.bottomRight.y) - quadOrigin.z),
                    // Frame Coord
                    (float) (frame.bottomRight.x),
                    (float) (frame.bottomRight.y),
            };
        } else {
            vertices = {
                    // Position
                    (float) (frame.topLeft.x - quadOrigin.x),
                    (float) (frame.topLeft.y - quadOrigin.y),
                    (float) (-quadOrigin.z),
                    // Frame Coord
                    (float) (frame.topLeft.x),
                    (float) (frame.topLeft.y),

                    // Position
                    (float) (frame.topRight.x - quadOrigin.x),
                    (float) (frame.topRight.y - quadOrigin.y),
                    (float) (-quadOrigin.z),
                    // Frame Coord
                    (float) (frame.topRight.x),
                    (float) (frame.topRight.y),

                    // Position
                    (float) (frame.bottomLeft.x - quadOrigin.x),
                    (float) (frame.bottomLeft.y - quadOrigin.y),
                    (float) (-quadOrigin.z),
                    // Frame Coord
                    (float) (frame.bottomLeft.x),
                    (float) (frame.bottomLeft.y),

                    // Position
                    (float) (frame.bottomRight.x - quadOrigin.x),
                    (float) (frame.bottomRight.y - quadOrigin.y),
                    (float) (-quadOrigin.z),
                    // Frame Coord
                    (float) (frame.bottomRight.x),
                    (float) (frame.bottomRight.y),
            };
        }
    }

    float tMinX = textureAttachment.widthFactor() * textureCoordinates.x;
    float tMaxX = textureAttachment.widthFactor() * (textureCoordinates.x + textureCoordinates.width);
    float tMinY = textureAttachment.heightFactor() * textureCoordinates.y;
    float tMaxY = textureAttachment.heightFactor() * (textureCoordinates.y + textureCoordinates.height);

    textureCoords = {tMinX, tMinY, tMaxX, tMinY, tMinX, tMaxY, tMaxX, tMaxY};
}

void Quad2dTessellatedOpenGl::prepareGlData(int program) {
    glUseProgram(program);

    if (!glDataBuffersGenerated) {
        glGenVertexArrays(1, &vao);
    }
    glBindVertexArray(vao);

    positionHandle = glGetAttribLocation(program, "vPosition");
    frameCoordHandle = glGetAttribLocation(program, "vFrameCoord");

    if (!glDataBuffersGenerated) {
        glGenBuffers(1, &vertexBuffer);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * vertices.size(), &vertices[0], GL_STATIC_DRAW);

    size_t stride = sizeof(GLfloat) * 5;
    glEnableVertexAttribArray(positionHandle);
    glVertexAttribPointer(positionHandle, 3, GL_FLOAT, false, stride, nullptr);
    glEnableVertexAttribArray(frameCoordHandle);
    glVertexAttribPointer(frameCoordHandle, 2, GL_FLOAT, false, stride, (float*)(sizeof(GLfloat) * 3));

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glBindVertexArray(0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "uOriginOffset");
    subdivisionFactorHandle = glGetUniformLocation(program, "uSubdivisionFactor");
    originHandle = glGetUniformLocation(program, "uOrigin");
    is3dHandle = glGetUniformLocation(program, "uIs3d");
    webMercatorHandle = glGetUniformLocation(program, "uWebMercator");

    glDataBuffersGenerated = true;
}

void Quad2dTessellatedOpenGl::prepareTextureCoordsGlData(int program) {
    glUseProgram(program);
    glBindVertexArray(vao);

    textureCoordinateHandle = glGetAttribLocation(program, "texCoordinate");
    if (textureCoordinateHandle < 0) {
        usesTextureCoords = false;
        return;
    }

    textureUniformHandle = glGetUniformLocation(program, "textureSampler");
    lookupTextureUniformHandle = glGetUniformLocation(program, "lookupTextureSampler");

    if (!texCoordBufferGenerated) {
        glGenBuffers(1, &textureCoordsBuffer);
        texCoordBufferGenerated = true;
    }

    glBindBuffer(GL_ARRAY_BUFFER, textureCoordsBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * textureCoords.size(), &textureCoords[0], GL_STATIC_DRAW);

    glEnableVertexAttribArray(textureCoordinateHandle);
    glVertexAttribPointer(textureCoordinateHandle, 2, GL_FLOAT, false, 0, nullptr);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    usesTextureCoords = true;
    textureCoordsReady = true;

    glBindVertexArray(0);
}

void Quad2dTessellatedOpenGl::removeGlBuffers() {
    terrain.clear();
    if (glDataBuffersGenerated) {
        glDeleteBuffers(1, &vertexBuffer);
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
}

void Quad2dTessellatedOpenGl::removeTextureCoordsGlBuffers() {
    if (textureCoordsReady) {
        if (texCoordBufferGenerated) {
            glDeleteBuffers(1, &textureCoordsBuffer);
            texCoordBufferGenerated = false;
        }
        textureCoordsReady = false;
    }
}

void Quad2dTessellatedOpenGl::loadTexture(const std::shared_ptr<::RenderingContextInterface> &context,
                               const std::shared_ptr<TextureHolderInterface> &textureHolder) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);

    const bool newlyAttached = textureAttachment.attach(textureHolder);
    if (newlyAttached) {
        computeGeometry(true);

        if (ready) {
            prepareTextureCoordsGlData(program);
        }
    }
    lookupTextureAttachment.clear();
}

void Quad2dTessellatedOpenGl::loadTextures(const std::shared_ptr<::RenderingContextInterface> &context,
                                           const std::shared_ptr<TextureHolderInterface> &textureHolder,
                                           const std::shared_ptr<TextureHolderInterface> &lookupHolder) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);

    const bool newlyAttached = textureAttachment.attach(textureHolder);
    if (newlyAttached) {
        computeGeometry(true);

        if (ready) {
            prepareTextureCoordsGlData(program);
        }
    }
    lookupTextureAttachment.attach(lookupHolder);
}

void Quad2dTessellatedOpenGl::removeTexture() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureAttachment.clear();
    lookupTextureAttachment.clear();
    removeTextureCoordsGlBuffers();
}

void Quad2dTessellatedOpenGl::renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                                int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin,
                                double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    render(context, renderPass, vpMatrix, mMatrix, origin, false, screenPixelAsRealMeterFactor, isScreenSpaceCoords);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void Quad2dTessellatedOpenGl::render(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                          int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin, bool isMasked,
                          double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || (usesTextureCoords && !textureCoordsReady) || !shaderProgram->isRenderable()) {
        disableDepthTest();
        return;
    }

    if (depthTestEnabled) {
        enableDepthTest();
    } else {
        disableDepthTest();
    }

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    glUseProgram(program);
    glBindVertexArray(vao);

    if (usesTextureCoords) {
        prepareTextureDraw(program);
    }

    prepareDraw(context, program);

    if (depthFreeRasterShader) {
        depthFreeRasterShader->applyDrawState(context, isScreenSpaceCoords, program);
    } else {
        shaderProgram->preRender(context, isScreenSpaceCoords);
    }

    if(shaderProgram->usesModelMatrix()) {
        glUniformMatrix4fv(mMatrixHandle, 1, false, (GLfloat *) mMatrix);
    }

    glUniform4f(originOffsetHandle, quadOrigin.x - origin.x, quadOrigin.y - origin.y, quadOrigin.z - origin.z, 0.0);

    glPatchParameteri(GL_PATCH_VERTICES, 4);

    glUniform1i(subdivisionFactorHandle, std::pow(2, subdivisionFactor));

    glUniform4f(originHandle, origin.x, origin.y, origin.z, 0.0);

    glUniform1i(is3dHandle, is3d);
    glUniform1i(webMercatorHandle, webMercator);

    if (!terrain.draw(std::static_pointer_cast<OpenGlContext>(context)->getTerrainMeshLocations(program), vpMatrix, mMatrix, origin)) glDrawArrays(GL_PATCHES, 0, 4);

    glBindVertexArray(0);

    glDisable(GL_BLEND);

    if (depthTestEnabled) {
        disableDepthTest();
    }
}

void Quad2dTessellatedOpenGl::prepareTextureDraw(int program) {
    if (!textureAttachment.isAttached()) {
        return;
    }

    // Set the active texture unit to texture unit 0.
    glActiveTexture(GL_TEXTURE0);

    // Bind the texture to this unit.
    glBindTexture(GL_TEXTURE_2D, textureAttachment.texture());
    if (textureFilterType.has_value()) {
        GLint filterParam = *textureFilterType == TextureFilterType::LINEAR ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filterParam);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filterParam);
    }

    // Tell the texture uniform sampler to use this texture in the shader by binding to texture unit 0.
    glUniform1i(textureUniformHandle, 0);

    if (lookupTextureAttachment.isAttached() && lookupTextureUniformHandle >= 0) {
        const int lookupUnit = getLookupTextureUnit();
        glActiveTexture(GL_TEXTURE0 + lookupUnit);
        glBindTexture(GL_TEXTURE_2D, lookupTextureAttachment.texture());
        if (textureFilterType.has_value()) {
            GLint filterParam = *textureFilterType == TextureFilterType::LINEAR ? GL_LINEAR : GL_NEAREST;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filterParam);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filterParam);
        }
        glUniform1i(lookupTextureUniformHandle, lookupUnit);
        glActiveTexture(GL_TEXTURE0);
    }
}

void Quad2dTessellatedOpenGl::setDebugLabel(const std::string &label) {
    // not used
}
