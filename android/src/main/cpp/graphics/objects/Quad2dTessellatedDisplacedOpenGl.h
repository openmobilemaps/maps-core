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

#include "Quad2dTessellatedOpenGl.h"

class Quad2dTessellatedDisplacedOpenGl : public Quad2dTessellatedOpenGl {
public:
    explicit Quad2dTessellatedDisplacedOpenGl(const std::shared_ptr<::BaseShaderProgramOpenGl> &shader);

    bool isReady() override;

    void loadTextures(const std::shared_ptr<::RenderingContextInterface> &context,
                      const std::shared_ptr<TextureHolderInterface> &textureHolder,
                      const std::shared_ptr<TextureHolderInterface> &lookupHolder) override;

    // drapes the quad onto the terrain height field bound by the context
    void setTerrainDisplacement(bool enabled, float heightOffset) override;

    void pause() override;

    void resume(const std::shared_ptr<::RenderingContextInterface> &context) override;

    void removeTexture() override;

protected:
    void prepareGlData(int program) override;

    void prepareDraw(const std::shared_ptr<::RenderingContextInterface> &context, int program) override;

    int getLookupTextureUnit() const override;

    bool terrainDisplacementEnabled = false;
    float terrainDisplacementOffset = 0.0f;
};
