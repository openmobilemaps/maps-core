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
#include "PolygonGroupShaderInterface.h"
#include "ShaderProgramInterface.h"
#include <vector>
#include <mutex>

class ColorPolygonGroup2dShaderOpenGl : public BaseShaderProgramOpenGl,
                                        public PolygonGroupShaderInterface,
                                        public std::enable_shared_from_this<ShaderProgramInterface> {
  public:
    ColorPolygonGroup2dShaderOpenGl(bool isStriped, bool projectOntoUnitSphere, bool extruded = false);

    virtual std::shared_ptr<ShaderProgramInterface> asShaderProgramInterface() override;

    virtual std::string getProgramName() override;

    virtual void setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) override;

    virtual void preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) override;

    virtual void setStyles(const ::SharedBytes & styles) override;

    virtual void setPatternTileOrigin(const ::Vec3D &tileOrigin, double scaleFactor) override;

    void setupGlObjects(const std::shared_ptr<::OpenGlContext> &context) override;

    void clearGlObjects() override;

    virtual bool usesModelMatrix() override { return false; };

    bool isExtruded() const { return extruded; }

    bool usesHardwareTessellation() const { return useTessellation; }

protected:
    ColorPolygonGroup2dShaderOpenGl(bool isStriped, bool unitSphere, bool extruded, bool patterned);
    virtual bool isRenderable() override;

    virtual std::string getVertexShader() override;

    virtual std::string getFragmentShader() override;

    std::string getTessellationControlShader();

    std::string getTessellationEvaluationShader();

  private:
    std::string getPolygonStylesUBODefinition(bool isStriped);

    const bool extruded;
    const bool patterned;
    bool isStriped = false;
    bool useTessellation = false;
    bool isUnitSphere = false;
    const std::string programName;

    std::recursive_mutex styleMutex;
    GLuint polygonStyleBuffer = 0;
    std::vector<GLfloat> polygonStyles;
    bool stylesUpdated = false;
    GLint numStyles = 0;

    std::vector<GLfloat> patternOffsets;
    bool patternOffsetsUpdated = false;

    const static GLuint STYLE_UBO_BINDING = 1;
    const static int MAX_NUM_STYLES = 16;
    const int sizeStyleValues = patterned ? 20 : (extruded ? 12 : 8);// isStriped ? 7 : 5 -> rounded to the nearest multiple of 16 bytes
    const int sizeStyleValuesArray = sizeStyleValues * MAX_NUM_STYLES;
};
