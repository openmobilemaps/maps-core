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
#include "MeshLitShaderInterface.h"
#include <mutex>
#include <vector>

class MeshLitShaderOpenGl : public BaseShaderProgramOpenGl,
                            public MeshLitShaderInterface,
                            public std::enable_shared_from_this<ShaderProgramInterface> {
  public:
    MeshLitShaderOpenGl();

    std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override;
    std::string getProgramName() override;
    void setupProgram(const std::shared_ptr<RenderingContextInterface> &context) override;
    void preRender(const std::shared_ptr<RenderingContextInterface> &context, bool isScreenSpaceCoords) override;
    void setColor(float red, float green, float blue, float alpha) override;
    void setSunPosition(const Vec3D &direction) override;
    void setCameraPosition(const Vec3D &position) override;
    void setShadingParameters(const MeshShadingParameters &parameters) override;
    bool usesModelMatrix() override { return true; }

  protected:
    std::string getVertexShader() override;
    std::string getFragmentShader() override;

  private:
    const std::string programName = "UBMAP_MeshLitShaderOpenGl";
    std::mutex dataMutex;
    std::vector<float> color = {1.0f, 1.0f, 1.0f, 1.0f};
    std::vector<float> sunDirection = {0.7f, 0.4f, 0.35f, 0.0f};
    std::vector<float> cameraPosition = {0.0f, 0.0f, 0.0f, 0.0f};
    std::vector<float> shadingParameters;
};
