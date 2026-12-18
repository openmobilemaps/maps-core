/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "Quad2dTessellatedDisplacedOpenGl.h"
#include "OpenGlContext.h"
#include "TextureHolderInterface.h"

Quad2dTessellatedDisplacedOpenGl::Quad2dTessellatedDisplacedOpenGl(
    const std::shared_ptr<::BaseShaderProgramOpenGl> &shader)
    : Quad2dTessellatedOpenGl(shader, true) {}

bool Quad2dTessellatedDisplacedOpenGl::isReady() {
    return ready && (!usesTextureCoords || textureAttachment.isAttached());
}

void Quad2dTessellatedDisplacedOpenGl::loadTextures(
    const std::shared_ptr<::RenderingContextInterface> &context,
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

void Quad2dTessellatedDisplacedOpenGl::setTerrainDisplacement(bool enabled, float heightOffset) {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    terrainDisplacementEnabled = enabled;
    terrainDisplacementOffset = heightOffset;
}

int Quad2dTessellatedDisplacedOpenGl::getLookupTextureUnit() const {
    // the height field levels start at BaseShaderProgramOpenGl::TERRAIN_FIELD_TEXTURE_UNIT
    return 1;
}

void Quad2dTessellatedDisplacedOpenGl::pause() {
    if (!clearOnPause) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    Quad2dTessellatedOpenGl::pause();
}

void Quad2dTessellatedDisplacedOpenGl::resume(const std::shared_ptr<::RenderingContextInterface> &context) {
    if (!clearOnPause) {
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    Quad2dTessellatedOpenGl::resume(context);
}

void Quad2dTessellatedDisplacedOpenGl::removeTexture() {
    std::lock_guard<std::recursive_mutex> lock(dataMutex);
    Quad2dTessellatedOpenGl::removeTexture();
}

void Quad2dTessellatedDisplacedOpenGl::prepareGlData(int program) {
    Quad2dTessellatedOpenGl::prepareGlData(program);
}

void Quad2dTessellatedDisplacedOpenGl::prepareDraw(const std::shared_ptr<::RenderingContextInterface> &context, int program) {
    const auto glContext = std::static_pointer_cast<OpenGlContext>(context);
    glContext->bindTerrainField(program, terrainDisplacementEnabled, terrainDisplacementOffset);
    terrain.setDisplacementBound(glContext->terrainDisplacementBound(terrainDisplacementEnabled, terrainDisplacementOffset));
}
