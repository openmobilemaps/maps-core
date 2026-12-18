/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "SphereEffectShaderOpenGl.h"
#include "OpenGlContext.h"
#include "OpenGlHelper.h"
#include <cstring>

const std::string SphereEffectShaderOpenGl::programName = "UBMAP_SphereEffectShaderOpenGl";

std::string SphereEffectShaderOpenGl::getProgramName() { return programName; }

void SphereEffectShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    // prepare shaders and OpenGL program
    int vertexShader = loadShader(GL_VERTEX_SHADER, getVertexShader());
    int fragmentShader = loadShader(GL_FRAGMENT_SHADER, getFragmentShader());

    int program = glCreateProgram();       // create empty OpenGL Program
    glAttachShader(program, vertexShader); // add the vertex shader to program
    glDeleteShader(vertexShader);
    glAttachShader(program, fragmentShader); // add the fragment shader to program
    glDeleteShader(fragmentShader);

    glLinkProgram(program); // create OpenGL program executables

    openGlContext->storeProgram(programName, program);
}

void SphereEffectShaderOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    int program = openGlContext->getProgram(programName);

    int mCoefficientsHandle = glGetUniformLocation(program, "vCoefficients");
    {
        std::lock_guard<std::mutex> lock(dataMutex);
        glUniformMatrix4fv(mCoefficientsHandle, 1, false, (GLfloat *)&coefficients[0]);
    }
}

void SphereEffectShaderOpenGl::setEllipse(const SharedBytes &coefficients) {
    std::lock_guard<std::mutex> lock(dataMutex);

    if(coefficients.elementCount > 0) {
        std::memcpy(this->coefficients.data(), (void *)coefficients.address,
                    coefficients.elementCount * coefficients.bytesPerElement);
    }
}

std::string SphereEffectShaderOpenGl::getVertexShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                              uniform mat4 umMatrix;
                                              in vec4 vPosition;
                                              in vec2 texCoordinate;
                                              out vec2 v_texcoord;

                                              void main() {
                                                  gl_Position = umMatrix * vPosition;
                                                  v_texcoord = texCoordinate;
                                              }
    );
}

std::string SphereEffectShaderOpenGl::getFragmentShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision highp float;
                                              uniform mat4 vCoefficients;
                                              in vec2 v_texcoord;
                                              out vec4 fragmentColor;

                                              void main() {
                                                  float y1 = v_texcoord.x;
                                                  float y2 = -v_texcoord.y;

                                                  // CPU-prepared local rays avoid cancellation near the globe.
                                                  vec3 direction = normalize(y1 * vCoefficients[0].xyz + y2 * vCoefficients[1].xyz + vCoefficients[2].xyz);
                                                  float R = length(cross(vCoefficients[3].xyz, direction));

                                                  float L = clamp((R - 1.0) * 5.0, -1.0, 1.0);

                                                  vec4 white = vec4(1.0,1.0,1.0,1.0);
                                                  vec4 blueOut = vec4(44.0/255.0,166.0/255.0,1.0,1.0);
                                                  vec4 blueClear = vec4(0.0,148.0/255.0,1.0,1.0);
                                                  float opacity = 0.7;

                                                  if (L > 0.0) {
                                                      float t = clamp(L * 2.4, 0.0, 1.0);

                                                      vec4 c, c2;
                                                      float alpha, alpha2;

                                                      if(t < 0.5) {
                                                          t = t / 0.5;
                                                          c = white;
                                                          alpha = 1.0;
                                                          c2 = blueOut;
                                                          alpha2 = 0.5;
                                                      } else {
                                                          t = (t - 0.5) / 0.5;
                                                          c = blueOut;
                                                          c2 = blueClear;
                                                          alpha = 0.5;
                                                          alpha2 = 0.0;
                                                      }

                                                      fragmentColor = ((1.0 - t) * alpha + t * alpha2) * ((1.0 - t) * c + t * c2) * opacity;
                                                  } else {
                                                      fragmentColor = vec4(1.0, 1.0, 1.0, 1.0) * (1.0 + L * 10.0);
                                                  }
//                                                  fragmentColor =  white * opacity;
                                              });
}

std::shared_ptr<ShaderProgramInterface> SphereEffectShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }
