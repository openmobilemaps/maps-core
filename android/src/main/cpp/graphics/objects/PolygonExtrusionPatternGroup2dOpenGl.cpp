/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonExtrusionPatternGroup2dOpenGl.h"

void PolygonExtrusionPatternGroup2dOpenGl::setupAdditionalAttributes() {
    const auto attribute = glGetAttribLocation(program, "vPattern");
    if (attribute >= 0) {
        glEnableVertexAttribArray(attribute);
        glVertexAttribPointer(attribute, 4, GL_FLOAT, false, vertexStride(true), reinterpret_cast<void *>(16 * sizeof(GLfloat)));
    }
    samplerHandle = glGetUniformLocation(program, "patternTextureSampler");
    textureFactorHandle = glGetUniformLocation(program, "uPatternTextureFactor");
}

void PolygonExtrusionPatternGroup2dOpenGl::bindAdditionalTextures() {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texture.isAttached() ? texture.texture() : 0);
    glUniform1i(samplerHandle, 1);
    glUniform2f(textureFactorHandle, texture.widthFactor(), texture.heightFactor());
}

void PolygonExtrusionPatternGroup2dOpenGl::loadTexture(const std::shared_ptr<RenderingContextInterface> &,
                                                     const std::shared_ptr<TextureHolderInterface> &textureHolder) {
    std::lock_guard lock(dataMutex);
    texture.attach(textureHolder);
}

void PolygonExtrusionPatternGroup2dOpenGl::removeTexture() {
    std::lock_guard lock(dataMutex);
    texture.clear();
}

void PolygonExtrusionPatternGroup2dOpenGl::clear() {
    std::lock_guard lock(dataMutex);
    texture.clear();
    PolygonGroup2dOpenGl::clear();
}
