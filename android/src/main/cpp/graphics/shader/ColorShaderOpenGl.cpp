/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "ColorShaderOpenGl.h"
#include "OpenGlContext.h"
#include "PackedDepthOpenGl.h"

ColorShaderOpenGl::ColorShaderOpenGl(bool projectOntoUnitSphere, bool writeFragmentDepth)
        : ColorShaderOpenGl(std::string(projectOntoUnitSphere ? "UBMAP_ColorShaderUnitSphereOpenGl" : "UBMAP_ColorShaderOpenGl"),
                            writeFragmentDepth)
{}

ColorShaderOpenGl::ColorShaderOpenGl(const std::string &programName, bool writeFragmentDepth)
        : writeFragmentDepth(writeFragmentDepth)
        , programName(writeFragmentDepth ? programName : programName + "NoFragmentDepth")
{}

std::string ColorShaderOpenGl::getProgramName() { return programName; }

void ColorShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
    setupProgram(context, programName, false);
}

void ColorShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context, const std::string &name,
                                     bool externalDepthTest) {
    const auto openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    const auto vertexSource = externalDepthTest
        ? OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
              precision highp float;
              uniform mat4 umMatrix;
              uniform vec4 uOriginOffset;
              layout(location = 0) in vec3 vPosition;
              layout(location = 1) in float vClipW;
              flat out highp float anchorDepth;
          ) + packedDepthOpenGl + R"(
              void main() {
                  gl_Position = uFrameUniforms.vpMatrix * ((umMatrix * vec4(vPosition, 1.0)) + uOriginOffset);
                  anchorDepth = packedDepthCodeFromClipW(vClipW);
              }
          )"
        : getVertexShader();
    const auto fragmentSource = externalDepthTest
        ? OMMVersionedGlesShaderCode(320 es, 300 es,
              precision highp float;
              uniform vec4 vColor;
              uniform highp sampler2D uExternalDepth;
              flat in highp float anchorDepth;
              out vec4 fragmentColor;
          ) + packedDepthOpenGl + OMMShaderCode(
              void main() {
                  if (anchorDepth > 0.0) {
                      vec4 sampleDepth = texelFetch(uExternalDepth, ivec2(gl_FragCoord.xy), 0);
                      if (sampleDepth.a > 0.0 && unpackDepthCode(sampleDepth.rgb) < anchorDepth) discard;
                  }
                  fragmentColor = vec4(vColor.rgb * vColor.a, vColor.a);
              }
          )
        : getFragmentShader();
    int vertexShader = loadShader(GL_VERTEX_SHADER, vertexSource);
    int fragmentShader = loadShader(GL_FRAGMENT_SHADER, fragmentSource, 1.0f, externalDepthTest || writeFragmentDepth);

    int program = glCreateProgram();       // create empty OpenGL Program
    glAttachShader(program, vertexShader); // add the vertex shader to program
    glDeleteShader(vertexShader);
    glAttachShader(program, fragmentShader); // add the fragment shader to program
    glDeleteShader(fragmentShader);
    glLinkProgram(program); // create OpenGL program executables

    checkGlProgramLinking(program);

    openGlContext->storeProgram(name, program);
}

void ColorShaderOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    int program = openGlContext->getProgram(programName);

    int mColorHandle = glGetUniformLocation(program, "vColor");
    {
        glUniform4fv(mColorHandle, 1, &color[0]);
        std::lock_guard<std::mutex> lock(dataMutex);
    }
}

GLint ColorShaderOpenGl::useExternalDepthProgram(const std::shared_ptr<::RenderingContextInterface> &context, GLuint texture) {
    static const std::string name = "UBMAP_ColorShaderExternalDepthOpenGl";
    const auto openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    GLint program = openGlContext->getProgram(name);
    if (program == 0) {
        setupProgram(context, name, true);
        program = openGlContext->getProgram(name);
    }

    glUseProgram(program);
    BaseShaderProgramOpenGl::preRender(context, true, program);
    {
        std::lock_guard<std::mutex> lock(dataMutex);
        glUniform4fv(glGetUniformLocation(program, "vColor"), 1, color.data());
    }

    glUniform1i(glGetUniformLocation(program, "uExternalDepth"), 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    return program;
}

void ColorShaderOpenGl::setColor(float red, float green, float blue, float alpha) {
    std::lock_guard<std::mutex> lock(dataMutex);
    color[0] = red;
    color[1] = green;
    color[2] = blue;
    color[3] = alpha;
}

std::string ColorShaderOpenGl::getVertexShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                        precision highp float;
                                        uniform mat4 umMatrix;
                                        uniform vec4 uOriginOffset;
                                        layout(location = 0) in vec4 vPosition;

                                        void main() {
                                            gl_Position = uFrameUniforms.vpMatrix * ((umMatrix * vPosition) + uOriginOffset);
                                        }
    );
}

std::string ColorShaderOpenGl::getFragmentShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                        precision mediump float;
                                        uniform vec4 vColor;
                                        out vec4 fragmentColor;

                                        void main() {
                                            fragmentColor = vColor;
                                            fragmentColor.a = 1.0;
                                            fragmentColor *= vColor.a;
                                        }
    );
}

std::shared_ptr<ShaderProgramInterface> ColorShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }
