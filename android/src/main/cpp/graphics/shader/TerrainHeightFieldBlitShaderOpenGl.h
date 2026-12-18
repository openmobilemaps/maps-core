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
#include "RectD.h"
#include "RenderingContextInterface.h"
#include "ShaderProgramInterface.h"
#include "TerrainHeightFieldBlitShaderInterface.h"
#include "Vec3F.h"

// Writes the decoded heights of one raster-dem tile into the RG32F terrain height field target: the
// quad's render system coordinates are mapped into the level window (see TerrainHeightField).
class TerrainHeightFieldBlitShaderOpenGl : public BaseShaderProgramOpenGl,
                                           public TerrainHeightFieldBlitShaderInterface,
                                           public std::enable_shared_from_this<ShaderProgramInterface> {
  public:
    std::string getProgramName() override;
    void setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) override;
    void preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) override;
    bool usesModelMatrix() override { return false; }

    void setWindow(const ::RectD &window) override;
    void setDecode(const ::Vec3F &decodeFactors, float decodeBaseShift) override;
    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override;

  protected:
    std::string getVertexShader() override;
    std::string getFragmentShader() override;

  private:
    ::RectD window = ::RectD(0.0, 0.0, 1.0, -1.0);
    ::Vec3F decodeFactors = ::Vec3F(1.0f, 0.0f, 0.0f);
    float decodeBaseShift = 0.0f;
    GLint windowHandle = -1;
    GLint decodeHandle = -1;
};
