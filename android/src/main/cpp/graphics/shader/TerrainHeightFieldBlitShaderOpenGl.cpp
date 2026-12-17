/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TerrainHeightFieldBlitShaderOpenGl.h"
#include "OpenGlContext.h"

std::string TerrainHeightFieldBlitShaderOpenGl::getProgramName() { return "UBMAP_TerrainHeightFieldBlitShaderOpenGl"; }

void TerrainHeightFieldBlitShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    int vertexShader = loadShader(GL_VERTEX_SHADER, getVertexShader());
    int fragmentShader = loadShader(GL_FRAGMENT_SHADER, getFragmentShader());
    int program = glCreateProgram();
    glAttachShader(program, vertexShader);
    glDeleteShader(vertexShader);
    glAttachShader(program, fragmentShader);
    glDeleteShader(fragmentShader);
    glLinkProgram(program);
    checkGlProgramLinking(program);
    openGlContext->storeProgram(getProgramName(), program);
    windowHandle = -1;
    decodeHandle = -1;
}

void TerrainHeightFieldBlitShaderOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);
    // heights replace the cleared target; no blending
    glDisable(GL_BLEND);
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    const int program = openGlContext->getProgram(getProgramName());
    if (windowHandle < 0 || decodeHandle < 0) {
        windowHandle = glGetUniformLocation(program, "uWindow");
        decodeHandle = glGetUniformLocation(program, "uDecode");
    }
    glUniform4f(windowHandle, static_cast<float>(window.x), static_cast<float>(window.y), static_cast<float>(window.width),
                static_cast<float>(window.height));
    glUniform4f(decodeHandle, decodeFactors.x, decodeFactors.y, decodeFactors.z, decodeBaseShift);
}

void TerrainHeightFieldBlitShaderOpenGl::setWindow(const ::RectD &window) { this->window = window; }

void TerrainHeightFieldBlitShaderOpenGl::setDecode(const ::Vec3F &decodeFactors, float decodeBaseShift) {
    this->decodeFactors = decodeFactors;
    this->decodeBaseShift = decodeBaseShift;
}

std::shared_ptr<ShaderProgramInterface> TerrainHeightFieldBlitShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }

std::string TerrainHeightFieldBlitShaderOpenGl::getVertexShader() {
    // The quad's vertices are render system coordinates (Quad2dOpenGl with is3d = false).
    // Keep north at clip y = +1 so the quad retains its front-facing winding under back-face culling.
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision highp float;
                                      uniform vec4 uWindow;
                                      in vec4 vPosition;
                                      in vec2 texCoordinate;
                                      out vec2 v_texcoord;

                                      void main() {
                                          vec2 uv = (vPosition.xy - uWindow.xy) / uWindow.zw;
                                          gl_Position = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
                                          v_texcoord = texCoordinate;
                                      }
    );
}

std::string TerrainHeightFieldBlitShaderOpenGl::getFragmentShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision highp float;
                                      uniform highp sampler2D textureSampler;
                                      uniform vec4 uDecode;
                                      in vec2 v_texcoord;
                                      out vec4 fragmentColor;

                                      float heightAt(ivec2 texel, ivec2 maxTexel) {
                                          vec3 rgb = texelFetch(textureSampler, clamp(texel, ivec2(0), maxTexel), 0).rgb;
                                          // Restore the exact 8-bit values, in case the sampler returns reduced precision.
                                          rgb = floor(rgb * 255.0 + 0.5) / 255.0;
                                          return dot(rgb, uDecode.xyz) - uDecode.w;
                                      }

                                      void main() {
                                          // Decode neighbour elevation to meters before interpolating to reduce precision issues
                                          ivec2 size = textureSize(textureSampler, 0);
                                          ivec2 maxTexel = size - ivec2(1);
                                          vec2 position = v_texcoord * vec2(size) - 0.5;
                                          vec2 base = floor(position);
                                          vec2 weight = position - base;
                                          ivec2 texel = ivec2(base);
                                          float northRow = mix(heightAt(texel, maxTexel), heightAt(texel + ivec2(1, 0), maxTexel), weight.x);
                                          float southRow = mix(heightAt(texel + ivec2(0, 1), maxTexel), heightAt(texel + ivec2(1, 1), maxTexel), weight.x);
                                          fragmentColor = vec4(mix(northRow, southRow, weight.y), 1.0, 0.0, 1.0);
                                      }
    );
}
