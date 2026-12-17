/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "GraphicsObjectInterface.h"
#include "RenderPassConfig.h"

class BaseGraphicsObjectOpenGl : public GraphicsObjectInterface {
public:
    virtual ~BaseGraphicsObjectOpenGl() = default;

    virtual void pause() override;
    virtual void resume(const std::shared_ptr<RenderingContextInterface> &context) override;

protected:
    // Keep in sync with MetalDepthConfiguration.drapedLayerToleranceMeters.
    static constexpr float drapedDepthToleranceMeters = 100.0f;

    static void enableDepthTest();
    static void disableDepthTest();

    // read-only depth test: draped/elevation-displaced geometry is tested against but must
    // not write depth, since it sits on top of (not instead of) the terrain mesh
    static void enableElevationDepthTest();

    // applies the stencil mask/render-pass-mask state shared by every masked/mask-writing
    // graphics object; a no-op (stencil test left disabled) when neither isMasked nor
    // renderPass.isPassMasked apply
    static void applyMaskStencilState(bool isMasked, const RenderPassConfig &renderPass, bool isMaskInversed);

    // Metal's setDepthBias(factor, slopeScale, clamp) equivalent for draped/elevation-displaced
    // triangle geometry (lines/polygons rendered as GL_TRIANGLES); GLES has no clamp parameter
    static void setElevationPolygonOffset(bool enabled, float factor, float units);

    static const bool clearOnPause;
};
