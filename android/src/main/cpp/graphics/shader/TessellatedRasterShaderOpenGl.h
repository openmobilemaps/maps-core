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

#include "RasterShaderOpenGl.h"
#include "RenderingContextInterface.h"
#include "TessellationSettings.h"

class TessellatedRasterShaderOpenGl : public RasterShaderOpenGl {
public:
    TessellatedRasterShaderOpenGl(bool projectOntoUnitSphere, bool visualizeSampling = false,
                                  bool allowDepthFreeProgram = false);

    std::string getProgramName() override;

    void setTexturedPolygonMode();
    bool requiresDepthTest() const { return depthTestRequired; }

protected:
    TessellatedRasterShaderOpenGl(const std::string &programName, bool visualizeSampling,
                                  bool allowDepthFreeProgram, bool requireDepthTest);

    GLuint createRasterProgram(bool writeFragmentDepth) override;

    std::string getVertexShader() override;

    virtual std::string getControlShader();

    virtual std::string getEvaluationShader();

#if HARDWARE_TESSELLATION_WIREFRAME_OPENGL
    virtual std::string getGeometryShader();
#endif

protected:
    bool texturedPolygonMode = false;
    std::string texturedPolygonProgramName;
    float clipPositionScale = 1.0f;

private:
    const bool depthTestRequired = false;
};
