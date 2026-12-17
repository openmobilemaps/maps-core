/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "LineGroup2dOpenGl.h"
#include "ColorLineGroup2dShaderOpenGl.h"
#include "TextureHolderInterface.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

LineGroup2dOpenGl::LineGroup2dOpenGl(const std::shared_ptr<BaseShaderProgramOpenGl> &shader)
    : shaderProgram(shader) {}

std::shared_ptr<GraphicsObjectInterface> LineGroup2dOpenGl::asGraphicsObject() { return shared_from_this(); }

bool LineGroup2dOpenGl::isReady() { return (ready && !dataUpdated); }


std::shared_ptr<IndexedGeometryInterface> LineGroup2dOpenGl::getGeometry() {
    std::lock_guard lock(dataMutex);
    return geometry;
}

void LineGroup2dOpenGl::setGeometry(const std::shared_ptr<IndexedGeometryInterface> &value) {
    auto shared = std::dynamic_pointer_cast<IndexedGeometryOpenGl>(value);
    if (!shared || (shared->kind != IndexedGeometryOpenGl::Kind::Line2d && shared->kind != IndexedGeometryOpenGl::Kind::Line3d)) throw std::invalid_argument("Incompatible geometry");
    std::lock_guard lock(dataMutex);
    geometry = std::move(shared);
    lineOrigin = geometry->origin;
    indexBufferSize = geometry->indexCount;
    ready = false;
    dataReady = true;
    is3d = geometry->kind == IndexedGeometryOpenGl::Kind::Line3d;
    simple = geometry->compactLineVertices;
    indexType = geometry->indexElementSize == sizeof(GLushort) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    dataUpdated = true;
}

void LineGroup2dOpenGl::setLines(const OwnedBytes &vertices, const OwnedBytes &indices, const Vec3D &origin, bool is3d) {
    const auto release = [](void *p) { ::operator delete(p); };
    std::unique_ptr<void, decltype(release)> vertexOwner(reinterpret_cast<void *>(vertices.address), release);
    std::unique_ptr<void, decltype(release)> indexOwner(reinterpret_cast<void *>(indices.address), release);
    auto resource = std::make_shared<IndexedGeometryOpenGl>(
        SharedBytes(vertices.address, vertices.elementCount, vertices.bytesPerElement),
        SharedBytes(indices.address, indices.elementCount, indices.bytesPerElement), origin,
        is3d ? IndexedGeometryOpenGl::Kind::Line3d : IndexedGeometryOpenGl::Kind::Line2d,
        vertices.bytesPerElement == (is3d ? sizeof(SimpleLineVertex3d) : sizeof(SimpleLineVertex)));
    setGeometry(resource);
}

void LineGroup2dOpenGl::setup(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::lock_guard setupLock(dataMutex);
    if (!geometry || geometry->indexCount == 0) {
        removeGlBuffers();
        ready = false;
        return;
    }

    if (isReady() || !dataReady) {
        return;
    }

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

    positionHandle = glGetAttribLocation(program, "position");
    extrudeHandle = glGetAttribLocation(program, "packedExtrude");
    lengthPrefixHandle = glGetAttribLocation(program, "lengthPrefix");
    lengthCorrectionHandle = glGetAttribLocation(program, "lengthCorrection");
    stylingIndexHandle = glGetAttribLocation(program, "stylingIndex");

    if (boundGeometry != geometry) {
        if (boundGeometry) boundGeometry->release();
        geometry->acquire(openGlContext, clearOnPause);
        boundGeometry = geometry;
    }
    vertexAttribBuffer = geometry->vertexBuffer;
    indexBuffer = geometry->indexBuffer;
    glBindBuffer(GL_ARRAY_BUFFER, vertexAttribBuffer);

    const size_t dimensionality = is3d ? 3 : 2;
    const size_t sizeAttribGroup = sizeof(GLfloat) * dimensionality;
    const size_t stride = simple
        ? (is3d ? sizeof(SimpleLineVertex3d) : sizeof(SimpleLineVertex))
        : (is3d ? sizeof(PackedLineVertex3d) : sizeof(PackedLineVertex));

    glEnableVertexAttribArray(positionHandle);
    glVertexAttribPointer(positionHandle, dimensionality, GL_FLOAT, false, stride, nullptr);

    glEnableVertexAttribArray(extrudeHandle);
    glVertexAttribIPointer(extrudeHandle, dimensionality, GL_UNSIGNED_INT, stride, (void *)sizeAttribGroup);
    const size_t compactStyleOffset = is3d ? offsetof(SimpleLineVertex3d, styling) : offsetof(SimpleLineVertex, styling);
    // Solid shaders do not consume distance. Bind an existing finite value so
    // the original shader input layout remains valid without storing distances.
    if (lengthPrefixHandle >= 0) {
        glEnableVertexAttribArray(lengthPrefixHandle);
        glVertexAttribPointer(lengthPrefixHandle, 1, GL_FLOAT, false, stride, (void *)(simple ? compactStyleOffset : (is3d ? offsetof(PackedLineVertex3d, lengthPrefix) : offsetof(PackedLineVertex, lengthPrefix))));
    }

    if (lengthCorrectionHandle >= 0) {
        glEnableVertexAttribArray(lengthCorrectionHandle);
        glVertexAttribPointer(lengthCorrectionHandle, 1, GL_FLOAT, false, stride, (void *)(simple ? compactStyleOffset : (is3d ? offsetof(PackedLineVertex3d, lengthCorrection) : offsetof(PackedLineVertex, lengthCorrection))));
    }

    glEnableVertexAttribArray(stylingIndexHandle);
    const size_t stylingOffset = simple
        ? (is3d ? offsetof(SimpleLineVertex3d, styling) : offsetof(SimpleLineVertex, styling))
        : (is3d ? offsetof(PackedLineVertex3d, styling) : offsetof(PackedLineVertex, styling));
    glVertexAttribPointer(stylingIndexHandle, 1, GL_FLOAT, false, stride, (void *)stylingOffset);

    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);

    glBindVertexArray(0);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

    mMatrixHandle = glGetUniformLocation(program, "umMatrix");
    originOffsetHandle = glGetUniformLocation(program, "originOffset");
    lineOriginHandle = glGetUniformLocation(program, "uLineOrigin");
    scaleFactorHandle = glGetUniformLocation(program, "scalingFactor");

    terrainDrapedHandle = glGetUniformLocation(program, "uTerrainDraped");
    viewportSizeHandle = glGetUniformLocation(program, "uViewportSize");
    isPassMaskedHandle = glGetUniformLocation(program, "uIsPassMasked");

    shaderProgram->setupGlObjects(openGlContext);

    dataUpdated = false;
    ready = true;
    glDataBuffersGenerated = true;
}

void LineGroup2dOpenGl::pause() {
    if (!clearOnPause) return;
    std::lock_guard lock(dataMutex);
    auto retainedGeometry = geometry;
    clear();
    geometry = std::move(retainedGeometry);
    dataReady = geometry != nullptr;
}

void LineGroup2dOpenGl::clear() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (glDataBuffersGenerated) {
        removeGlBuffers();
        shaderProgram->clearGlObjects();
        ready = false;
    }
    geometry.reset();
    dataReady = false;
}

void LineGroup2dOpenGl::removeGlBuffers() {
    if (glDataBuffersGenerated) {
        if (boundGeometry) boundGeometry->release();
        boundGeometry.reset();
        glDeleteVertexArrays(1, &vao);
        glDataBuffersGenerated = false;
    }
}

void LineGroup2dOpenGl::setIsInverseMasked(bool inversed) { isMaskInversed = inversed; }

void LineGroup2dOpenGl::setTerrainDisplacement(bool enabled, float heightOffset) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrainDisplacementEnabled = enabled;
    terrainDisplacementOffset = heightOffset;
}

void LineGroup2dOpenGl::setTerrainDraped(bool draped) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrainDraped = draped;
}

void LineGroup2dOpenGl::render(const std::shared_ptr<::RenderingContextInterface> &context, const RenderPassConfig &renderPass,
                               int64_t vpMatrix, int64_t mMatrix, const ::Vec3D &origin, bool isMasked,
                               double screenPixelAsRealMeterFactor, bool isScreenSpaceCoords) {
    disableDepthTest();

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    if (!ready || !shaderProgram->isRenderable()) {
        return;
    }

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);

    const bool hasElevation = terrainDisplacementEnabled.value_or(false);
    const bool draped = hasElevation || terrainDraped;
    const auto lineShader = std::dynamic_pointer_cast<ColorLineGroup2dShaderOpenGl>(shaderProgram);
    const bool twoSided = is3d && lineShader && lineShader->rendersVerticalLines();
    const bool testsTerrainDepth = draped || (is3d && !isScreenSpaceCoords &&
        (twoSided || !terrainDisplacementEnabled.has_value() || openGlContext->hasTerrainHeightField()));
    if (testsTerrainDepth) {
        enableElevationDepthTest();
    }

    applyMaskStencilState(isMasked, renderPass, isMaskInversed);

    // Add program to OpenGL environment
    glUseProgram(program);

    glBindVertexArray(vao);

    if(shaderProgram->usesModelMatrix()) {
        glUniformMatrix4fv(mMatrixHandle, 1, false, (GLfloat *)mMatrix);
    }

    glUniform4f(originOffsetHandle, lineOrigin.x - origin.x, lineOrigin.y - origin.y, lineOrigin.z - origin.z, 0.0);
    glUniform4f(lineOriginHandle, lineOrigin.x, lineOrigin.y, lineOrigin.z, 0.0);
    glUniform1i(isPassMaskedHandle, renderPass.isPassMasked);

    glUniform1i(terrainDrapedHandle, draped);
    if (is3d) {
        Vec2I viewportSize = context->getViewportSize();
        glUniform2f(viewportSizeHandle, std::max(1, viewportSize.x), std::max(1, viewportSize.y));
    }
    openGlContext->bindTerrainField(program, hasElevation, terrainDisplacementOffset);

    shaderProgram->setDrapedDepthToleranceMeters(draped ? drapedDepthToleranceMeters : 0.0f);
    shaderProgram->preRender(openGlContext, isScreenSpaceCoords);

    // Draw vertical ribbons from both sides without changing the context's
    // frame-wide culling policy or leaving later objects unculled.
    const bool restoreCulling = twoSided && glIsEnabled(GL_CULL_FACE);
    if (restoreCulling) glDisable(GL_CULL_FACE);

    // Draw the triangle
    glDrawElements(GL_TRIANGLES, indexBufferSize, indexType, nullptr);

    if (renderPass.isPassMasked) {
        glUniform1i(isPassMaskedHandle, false);
        glDrawElements(GL_TRIANGLES, indexBufferSize, indexType, nullptr);
    }

    if (restoreCulling) glEnable(GL_CULL_FACE);

    if (testsTerrainDepth) {
        disableDepthTest();
    }

    glBindVertexArray(0);

    glDisable(GL_BLEND);
}

void LineGroup2dOpenGl::setDebugLabel(const std::string &label) {
    // not used
}
