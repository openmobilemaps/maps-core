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

#include "PolygonGroup2dOpenGl.h"
#include "PolygonExtrusionPatternGroup2dInterface.h"

class PolygonExtrusionPatternGroup2dOpenGl final : public PolygonGroup2dOpenGl,
                                                 public PolygonExtrusionPatternGroup2dInterface {
public:
    using PolygonGroup2dOpenGl::PolygonGroup2dOpenGl;
    std::shared_ptr<PolygonGroup2dInterface> asPolygonGroup2dInterface() override { return shared_from_this(); }
    void loadTexture(const std::shared_ptr<RenderingContextInterface> &context,
                     const std::shared_ptr<TextureHolderInterface> &textureHolder) override;
    void removeTexture() override;
    void clear() override;

protected:
    size_t vertexStride(bool) const override { return 20 * sizeof(GLfloat); }
    void setupAdditionalAttributes() override;
    void bindAdditionalTextures() override;

private:
    TextureAttachment texture;
    GLint samplerHandle = -1;
    GLint textureFactorHandle = -1;
};
