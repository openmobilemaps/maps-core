/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Quad2dOpenGl.h"
#include "RasterShaderOpenGl.h"
#include <algorithm>
#include "TextureHolderInterface.h"
#include "TextureFilterType.h"
#include <cmath>
#include <cstring>
#include "Logger.h"
#include "WebMercatorTessellation.h"
#include "TextureProjection.h"

Quad2dOpenGl::Quad2dOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader)
    : shaderProgram(shader) {}

bool Quad2dOpenGl::isReady() { return ready && (!usesTextureCoords || textureAttachment.isAttached()); }

std::shared_ptr<GraphicsObjectInterface> Quad2dOpenGl::asGraphicsObject() { return shared_from_this(); }

std::shared_ptr<MaskingObjectInterface> Quad2dOpenGl::asMaskingObject() { return shared_from_this(); }

void Quad2dOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (glDataBuffersGenerated) {
        removeGlBuffers();
    }
    if (textureCoordsReady) {
        removeTextureCoordsGlBuffers();
    }
    textureAttachment.clear();
    lookupTextureAttachment.clear();
    ready = false;
}

void Quad2dOpenGl::pause() {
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

void Quad2dOpenGl::resume(const std::shared_ptr<::RenderingContextInterface> &context) {
    if (!clearOnPause) {
        return;
    }
    textureAttachment.attach();
    lookupTextureAttachment.attach();
    setup(context);
}

void Quad2dOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

void Quad2dOpenGl::setFrame(const Quad3dD &frame, const RectD &textureCoordinates, const Vec3D &origin, bool is3d) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    ready = false;
    usesCustomGeometry = false;
    this->frame = frame;
    this->textureCoordinates = textureCoordinates;
    this->quadOrigin = origin;
    this->is3d = is3d;
    if (is3d) {
        std::vector<float> control;
        const Vec3D corners[] = {frame.topLeft, frame.topRight, frame.bottomLeft, frame.bottomRight};
        for (int i = 0; i < 4; ++i) {
            const auto &c = corners[i];
            control.insert(control.end(), {float(std::sin(c.y)*std::cos(c.x)-origin.x), float(std::cos(c.y)-origin.y), float(-std::sin(c.x)*std::sin(c.y)-origin.z), 0,
                float(c.x), float(c.y), float(textureCoordinates.x + (i%2)*textureCoordinates.width), float(textureCoordinates.y+(i/2)*textureCoordinates.height),0,0,0,0});
        }
        terrain.setGeometry(djinni::DataRef(control.data(), control.size()*4), djinni::DataRef(0), origin, webMercator);
    }

}

void Quad2dOpenGl::setTextureProjection(TextureProjection projection) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    const bool enabled = projection == TextureProjection::WEB_MERCATOR;
    if (webMercator != enabled) {
        webMercator = enabled;
        ready = false;
    }
}

void Quad2dOpenGl::setCustomGeometry(const ::SharedBytes &vertices_, const ::SharedBytes &indices_, const ::Vec3D &origin, bool is3d) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    ready = false;
    textureCoordsReady = false;
    usesCustomGeometry = true;
    this->quadOrigin = origin;
    this->is3d = is3d;

    if (indices_.elementCount > 0) {
        customIndices.resize(indices_.elementCount);
        std::memcpy(customIndices.data(), reinterpret_cast<void *>(indices_.address), indices_.elementCount * indices_.bytesPerElement);
    } else {
        customIndices.clear();
    }

    int vertexCount = 0;
    for (auto index : customIndices) {
        vertexCount = std::max(vertexCount, static_cast<int>(index) + 1);
    }

    const auto *source = reinterpret_cast<const float *>(vertices_.address);
    const int stride = vertexCount > 0 ? vertices_.elementCount / vertexCount : 0;
    if (is3d && (stride == 8 || stride == 12)) {
        std::vector<float> control;
        for (int i=0;i<vertexCount;++i) {
            const float *v=source+i*stride;
            const double x=v[0]+origin.x,y=v[1]+origin.y,z=v[2]+origin.z;
            const double radius=std::sqrt(x*x+y*y+z*z);
            const float fx=stride==12?v[4]:float(std::atan2(z,-x));
            const float fy=stride==12?v[5]:float(-std::acos(std::clamp(y/std::max(radius,1e-30),-1.0,1.0)));
            const int uv=stride==12?6:4;
            control.insert(control.end(),{v[0],v[1],v[2],0,fx,fy,v[uv],v[uv+1],stride==12?v[8]:v[6],0,0,0});
        }
        terrain.setGeometry(djinni::DataRef(control.data(),control.size()*4),djinni::DataRef(reinterpret_cast<void *>(indices_.address),indices_.elementCount*indices_.bytesPerElement),origin,webMercator);
    }

    const int uvOffset = stride >= 12 ? 6 : 4;

    vertices.clear();
    unscaledTextureCoords.clear();
    if (vertexCount == 0 || source == nullptr || (stride != 8 && stride != 12)) {
        return;
    }

    vertices.reserve(vertexCount * 3);
    unscaledTextureCoords.reserve(vertexCount * 2);
    for (int i = 0; i < vertexCount; ++i) {
        const int base = i * stride;
        vertices.push_back(source[base]);
        vertices.push_back(source[base + 1]);
        vertices.push_back(source[base + 2]);
        unscaledTextureCoords.push_back(source[base + uvOffset]);
        unscaledTextureCoords.push_back(source[base + uvOffset + 1]);
    }
    updateCustomTextureCoords();
}

void Quad2dOpenGl::setSubdivisionFactor(int32_t factor) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrain.setSubdivisionFactor(factor);
    factor = std::clamp(factor, 0, 9);
    if (factor != subdivisionFactor) {
        subdivisionFactor = factor;
        ready = false;
    }
}

void Quad2dOpenGl::setMinMagFilter(TextureFilterType filterType) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureFilterType = filterType;
}

void Quad2dOpenGl::setup(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (ready) {
        return;
    }

    computeGeometry(false);

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    depthFreeRasterShader = !usesDepthTest() ? std::dynamic_pointer_cast<RasterShaderOpenGl>(shaderProgram) : nullptr;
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

    prepareGlData(program, *openGlContext);
    prepareTextureCoordsGlData(program);

    ready = true;
}

void Quad2dOpenGl::computeGeometry(bool texCoordsOnly) {
    // The caller holds dataMutex.
    if (usesCustomGeometry) {
        if (texCoordsOnly) {
            updateCustomTextureCoords();
        }
        return;
    }

    const float textureWidthFactor = textureAttachment.isSet() ? textureAttachment.widthFactor() : 1.0f;
    const float textureHeightFactor = textureAttachment.isSet() ? textureAttachment.heightFactor() : 1.0f;

    if (terrain.enabled() || subdivisionFactor == 0) {
        if (!texCoordsOnly) {
            if (is3d) {
                vertices = {
                        (float) (1.0 * std::sin(frame.topLeft.y) * std::cos(frame.topLeft.x) - quadOrigin.x),
                        (float) (1.0 * cos(frame.topLeft.y) - quadOrigin.y),
                        (float) (-1.0 * std::sin(frame.topLeft.x) * std::sin(frame.topLeft.y) - quadOrigin.z),

                        (float) (1.0 * std::sin(frame.bottomLeft.y) * std::cos(frame.bottomLeft.x) - quadOrigin.x),
                        (float) (1.0 * cos(frame.bottomLeft.y) - quadOrigin.y),
                        (float) (-1.0 * std::sin(frame.bottomLeft.x) * std::sin(frame.bottomLeft.y) - quadOrigin.z),

                        (float) (1.0 * std::sin(frame.bottomRight.y) * std::cos(frame.bottomRight.x) - quadOrigin.x),
                        (float) (1.0 * cos(frame.bottomRight.y) - quadOrigin.y),
                        (float) (-1.0 * std::sin(frame.bottomRight.x) * std::sin(frame.bottomRight.y) - quadOrigin.z),

                        (float) (1.0 * std::sin(frame.topRight.y) * std::cos(frame.topRight.x) - quadOrigin.x),
                        (float) (1.0 * cos(frame.topRight.y) - quadOrigin.y),
                        (float) (-1.0 * std::sin(frame.topRight.x) * std::sin(frame.topRight.y) - quadOrigin.z),
                };
            } else {
                vertices = {
                        (float) (frame.topLeft.x - quadOrigin.x), (float) (frame.topLeft.y - quadOrigin.y), (float) (-quadOrigin.z),
                        (float) (frame.bottomLeft.x - quadOrigin.x), (float) (frame.bottomLeft.y - quadOrigin.y), (float) (-quadOrigin.z),
                        (float) (frame.bottomRight.x - quadOrigin.x), (float) (frame.bottomRight.y - quadOrigin.y), (float) (-quadOrigin.z),
                        (float) (frame.topRight.x - quadOrigin.x), (float) (frame.topRight.y - quadOrigin.y), (float) (-quadOrigin.z),
                };
            }
        }

        float tMinX = textureWidthFactor * textureCoordinates.x;
        float tMaxX = textureWidthFactor * (textureCoordinates.x + textureCoordinates.width);
        float tMinY = textureHeightFactor * textureCoordinates.y;
        float tMaxY = textureHeightFactor * (textureCoordinates.y + textureCoordinates.height);

        textureCoords = {tMinX, tMinY, tMinX, tMaxY, tMaxX, tMaxY, tMaxX, tMinY};

        return;
    }

    const int segments = 1 << subdivisionFactor;
    const int vertexCount = (segments + 1) * (segments + 1);
    textureCoords.resize(vertexCount * 2);
    auto *uv = textureCoords.data();
    for (int column = 0; column <= segments; ++column) {
        const float uFraction = column / static_cast<float>(segments);
        const float u = textureWidthFactor * (textureCoordinates.x + uFraction * textureCoordinates.width);
        for (int row = 0; row <= segments; ++row) {
            const float vFraction = row / static_cast<float>(segments);
            *uv++ = u;
            *uv++ = textureHeightFactor * (textureCoordinates.y + vFraction * textureCoordinates.height);
        }
    }
    if (texCoordsOnly) {
        return;
    }

    const float topDx = frame.topRight.x - frame.topLeft.x;
    const float topDy = frame.topRight.y - frame.topLeft.y;
    const float leftDx = frame.bottomLeft.x - frame.topLeft.x;
    const float leftDy = frame.bottomLeft.y - frame.topLeft.y;
    const float rightDx = frame.bottomRight.x - frame.topRight.x;
    const float rightDy = frame.bottomRight.y - frame.topRight.y;

    // Tiles with equal latitudes along each horizontal edge share the Mercator rows.
    const bool sharedMercatorRows = webMercator && frame.topLeft.y == frame.topRight.y && frame.bottomLeft.y == frame.bottomRight.y;
    std::vector<double> mercatorRows;
    if (sharedMercatorRows) {
        const double top = WebMercatorTessellation::y(frame.topLeft.y);
        const double delta = WebMercatorTessellation::y(frame.bottomLeft.y) - top;
        mercatorRows.resize(segments + 1);
        for (int row = 0; row <= segments; ++row) {
            const float vFraction = row / static_cast<float>(segments);
            mercatorRows[row] = WebMercatorTessellation::theta(top + vFraction * delta);
        }
    }

    vertices.resize(vertexCount * 3);
    auto *position = vertices.data();
    for (int column = 0; column <= segments; ++column) {
        const float uFraction = column / static_cast<float>(segments);
        const float startX = frame.topLeft.x + uFraction * topDx;
        const float startY = frame.topLeft.y + uFraction * topDy;
        const double downX = (1.0 - uFraction) * leftDx + uFraction * rightDx;
        const double downY = (1.0 - uFraction) * leftDy + uFraction * rightDy;
        double mercatorTop = 0.0;
        double mercatorDelta = 0.0;
        if (webMercator && !sharedMercatorRows) {
            const double topTheta = frame.topLeft.y + uFraction * (frame.topRight.y - frame.topLeft.y);
            const double bottomTheta = frame.bottomLeft.y + uFraction * (frame.bottomRight.y - frame.bottomLeft.y);
            mercatorTop = WebMercatorTessellation::y(topTheta);
            mercatorDelta = WebMercatorTessellation::y(bottomTheta) - mercatorTop;
        }
        for (int row = 0; row <= segments; ++row) {
            const float vFraction = row / static_cast<float>(segments);
            const double x = startX + static_cast<float>(vFraction * downX);
            double y = startY + static_cast<float>(vFraction * downY);
            if (webMercator) {
                y = sharedMercatorRows ? mercatorRows[row] : WebMercatorTessellation::theta(mercatorTop + vFraction * mercatorDelta);
            }
            if (is3d) {
                const double sinY = std::sin(y);
                *position++ = sinY * std::cos(x) - quadOrigin.x;
                *position++ = std::cos(y) - quadOrigin.y;
                *position++ = -std::sin(x) * sinY - quadOrigin.z;
            } else {
                *position++ = x - quadOrigin.x;
                *position++ = y - quadOrigin.y;
                *position++ = -quadOrigin.z;
            }
        }
    }
}

void Quad2dOpenGl::updateCustomTextureCoords() {
    textureCoords.clear();
    textureCoords.reserve(unscaledTextureCoords.size());

    const float textureWidthFactor = textureAttachment.isSet() ? textureAttachment.widthFactor() : 1.0f;
    const float textureHeightFactor = textureAttachment.isSet() ? textureAttachment.heightFactor() : 1.0f;

    for (size_t i = 0; i + 1 < unscaledTextureCoords.size(); i += 2) {
        textureCoords.push_back(textureWidthFactor * unscaledTextureCoords[i]);
        textureCoords.push_back(textureHeightFactor * unscaledTextureCoords[i + 1]);
    }
}

void Quad2dOpenGl::prepareGlData(int program, OpenGlContext &context) {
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
    glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * vertices.size(), vertices.data(), GL_STATIC_DRAW);

    // enable vPosition attribs
    glEnableVertexAttribArray(positionHandle);
    glVertexAttribPointer(positionHandle, 3, GL_FLOAT, false, 0, nullptr);

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    if (usesCustomGeometry) {
        if (privateIndexBuffer == 0) {
            glGenBuffers(1, &privateIndexBuffer);
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, privateIndexBuffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLushort) * customIndices.size(), customIndices.data(), GL_STATIC_DRAW);
        indexCount = static_cast<GLsizei>(customIndices.size());
    } else {
        indexCount = context.bindQuadIndexBuffer(terrain.enabled() ? 0 : subdivisionFactor, privateIndexBuffer);
    }

    glBindVertexArray(0);

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "uOriginOffset");

    glDataBuffersGenerated = true;
}

void Quad2dOpenGl::prepareTextureCoordsGlData(int program) {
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
    glBufferData(GL_ARRAY_BUFFER, sizeof(GLfloat) * textureCoords.size(), textureCoords.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(textureCoordinateHandle);
    glVertexAttribPointer(textureCoordinateHandle, 2, GL_FLOAT, false, 0, nullptr);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    usesTextureCoords = true;
    textureCoordsReady = true;

    glBindVertexArray(0);
}

void Quad2dOpenGl::removeGlBuffers() {
    terrain.clear();
    if (glDataBuffersGenerated) {
        glDeleteBuffers(1, &vertexBuffer);
        if (privateIndexBuffer != 0) {
            glDeleteBuffers(1, &privateIndexBuffer);
            privateIndexBuffer = 0;
        }
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
}

void Quad2dOpenGl::removeTextureCoordsGlBuffers() {
    if (textureCoordsReady) {
        if (texCoordBufferGenerated) {
            glDeleteBuffers(1, &textureCoordsBuffer);
            texCoordBufferGenerated = false;
        }
        textureCoordsReady = false;
    }
}

void Quad2dOpenGl::loadTexture(const std::shared_ptr<::RenderingContextInterface> &context,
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

void Quad2dOpenGl::loadTextures(const std::shared_ptr<::RenderingContextInterface> &context,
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

void Quad2dOpenGl::removeTexture() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    textureAttachment.clear();
    lookupTextureAttachment.clear();
    removeTextureCoordsGlBuffers();
}

void Quad2dOpenGl::renderAsMask(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                                int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin,
                                double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    render(context, renderPass, vpMatrix, mMatrix, origin, false, screenPixelAsRealMeterFactor, isScreenSpaceCoords);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void Quad2dOpenGl::render(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                          int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin, bool isMasked,
                          double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    disableDepthTest();

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || (usesTextureCoords && !textureCoordsReady) || !shaderProgram->isRenderable())
        return;

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    glUseProgram(program);
    glBindVertexArray(vao);

    if (usesTextureCoords) {
        prepareTextureDraw(program);
    }

    if (depthFreeRasterShader) {
        depthFreeRasterShader->applyDrawState(context, isScreenSpaceCoords, program);
    } else {
        shaderProgram->preRender(context, isScreenSpaceCoords);
    }

    if(shaderProgram->usesModelMatrix()) {
        glUniformMatrix4fv(mMatrixHandle, 1, false, (GLfloat *) mMatrix);
    }

    glUniform4f(originOffsetHandle, quadOrigin.x - origin.x, quadOrigin.y - origin.y, quadOrigin.z - origin.z, 0.0);

    // Draw the triangles
    const bool terrainDepth = usesDepthTest();
    if (terrainDepth) enableDepthTest();
    std::static_pointer_cast<OpenGlContext>(context)->bindTerrainField(program, false, 0.0f);
    terrain.setDisplacementBound(0.0f);
    if (!is3d || !terrain.draw(std::static_pointer_cast<OpenGlContext>(context)->getTerrainMeshLocations(program),vpMatrix,mMatrix,origin,false))
        glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_SHORT, nullptr);
    if (terrainDepth) disableDepthTest();

    glBindVertexArray(0);

    glDisable(GL_BLEND);
}

void Quad2dOpenGl::prepareTextureDraw(int program) {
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
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, lookupTextureAttachment.texture());
        if (textureFilterType.has_value()) {
            GLint filterParam = *textureFilterType == TextureFilterType::LINEAR ? GL_LINEAR : GL_NEAREST;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filterParam);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filterParam);
        }
        glUniform1i(lookupTextureUniformHandle, 1);
    }
}

void Quad2dOpenGl::setDebugLabel(const std::string &label) {
    // not used
}
