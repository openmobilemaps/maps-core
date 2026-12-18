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

#include "TessellatedRasterShaderOpenGl.h"

class TessellatedDisplacedRasterShaderOpenGl : public TessellatedRasterShaderOpenGl {
public:
  explicit TessellatedDisplacedRasterShaderOpenGl(bool projectOntoUnitSphere, bool visualizeSampling = false);

protected:
  explicit TessellatedDisplacedRasterShaderOpenGl(const std::string &programName);
  std::string getFragmentShader() override;

  std::string getEvaluationShader() override;

private:
#ifdef __ANDROID__
    // Small clip coordinates can collapse terrain triangles on certain devices.
    static constexpr float terrainClipPositionScale = 65536.0f;
#else
    static constexpr float terrainClipPositionScale = 1.0f;
#endif

    const bool visualizeSampling;
};
