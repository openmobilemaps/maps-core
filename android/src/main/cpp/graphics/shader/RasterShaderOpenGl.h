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

#include "BaseShaderProgramOpenGl.h"
#include "ShaderProgramInterface.h"
#include "RasterShaderInterface.h"
#include "RenderingContextInterface.h"
#include "RasterShaderStyle.h"
#include <vector>

class RasterShaderOpenGl : public BaseShaderProgramOpenGl,
                           public RasterShaderInterface,
                           public std::enable_shared_from_this<ShaderProgramInterface> {
public:
    // With allowDepthFreeProgram enabled, draws using that variant call applyDrawState() instead of preRender().
    // When enabling, ensure applyDrawState() is sufficient to prepare the depth-free draw.
    RasterShaderOpenGl(bool projectOntoUnitSphere, bool visualizeSampling = false,
                       bool allowDepthFreeProgram = false);
    RasterShaderOpenGl(const std::string &programName, bool visualizeSampling = false,
                       bool allowDepthFreeProgram = false);

    std::string getProgramName() override;

    // Returns zero if the depth-free variant is disabled or fails to link.
    int getOrCreateDepthFreeProgram(const std::shared_ptr<OpenGlContext> &context);
    void applyDrawState(const std::shared_ptr<RenderingContextInterface> &context, bool isScreenSpaceCoords, GLuint program);

    void setupProgram(const std::shared_ptr<RenderingContextInterface> &context) override;

    void preRender(const std::shared_ptr<RenderingContextInterface> &context, bool isScreenSpaceCoords) override;

    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override;

    void setStyle(const RasterShaderStyle &style) override;

    // no terrain depth reference on OpenGL yet: draped tiles keep writing depth
    void setDrapedDepth(bool writesDepth, float toleranceMeters) override {}


protected:
  virtual GLuint createRasterProgram(bool writeFragmentDepth);
  static std::string getRasterFragmentShaderCode();
  std::string getVertexShader() override;

  std::string getFragmentShader() override;

private:
    const std::string programName;
    const bool visualizeSampling;
    const bool allowDepthFreeProgram;

    std::mutex dataMutex;
    // [0..6] raster style
    std::vector<GLfloat> styleValues = {1.0, 1.0, 0.0, 0.0, 1.0, 1.0, 0.0};
};
