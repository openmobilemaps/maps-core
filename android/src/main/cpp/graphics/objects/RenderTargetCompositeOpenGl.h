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

#include "BaseGraphicsObjectOpenGl.h"
#include "RenderTargetCompositeInterface.h"
#include "RenderTargetInterface.h"
#include "opengl_wrapper.h"
#include <mutex>

/// Composites offscreen mesh color onto the map, rejecting pixels where terrain is closer.
class RenderTargetCompositeOpenGl : public BaseGraphicsObjectOpenGl,
                                    public RenderTargetCompositeInterface,
                                    public std::enable_shared_from_this<RenderTargetCompositeOpenGl> {
  public:
    bool isReady() override;
    void setup(const std::shared_ptr<RenderingContextInterface> &context) override;
    void clear() override;
    void render(const std::shared_ptr<RenderingContextInterface> &context, const RenderPassConfig &renderPass, int64_t vpMatrix,
                int64_t mMatrix, const Vec3D &origin, bool isMasked, double screenPixelAsRealMeterFactor,
                bool isScreenSpaceCoords) override;
    void setIsInverseMasked(bool inversed) override;
    void setDebugLabel(const std::string &label) override;

    void setSourceRenderTarget(const std::shared_ptr<RenderTargetInterface> &target) override;
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override;

  private:
    std::shared_ptr<RenderTargetInterface> sourceTarget;
    GLuint program = 0;
    GLuint vertexArray = 0;
    GLint colorTextureHandle = -1;
    GLint depthTextureHandle = -1;
    bool ready = false;
    std::mutex mutex;
};
