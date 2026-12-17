/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TextInstancedShaderOpenGl.h"
#include "OpenGlContext.h"
#include "OpenGlHelper.h"


TextInstancedShaderOpenGl::TextInstancedShaderOpenGl(bool projectOntoUnitSphere)
        : projectOntoUnitSphere(projectOntoUnitSphere),
          programName(projectOntoUnitSphere ? "UBMAP_TextInstancedUnitSphereShaderOpenGl" : "UBMAP_TextInstancedShaderOpenGl") {}

const int TextInstancedShaderOpenGl::BYTE_SIZE_TEXT_STYLES = 4 * sizeof(GLfloat); // Ensure consistency with style buffer creation and shader code below. CAUTION! Padded to 16 bytes due to std140!
const int TextInstancedShaderOpenGl::MAX_NUM_TEXT_STYLES = 16384 / BYTE_SIZE_TEXT_STYLES; // guaranteed by GL ES 3.2 min 16384 bytes

std::string TextInstancedShaderOpenGl::getProgramName() { return programName; }

void TextInstancedShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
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

    checkGlProgramLinking(program);

    openGlContext->storeProgram(programName, program);
}

void TextInstancedShaderOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);

    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    if (!aspectRatioHandle) {
        aspectRatioHandle = glGetUniformLocation(program, "uAspectRatio");
    }
    glUniform1f(*aspectRatioHandle, openGlContext->getAspectRatio());
}

std::string TextInstancedShaderOpenGl::getVertexShader() {
    return projectOntoUnitSphere ?
    OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                               uniform mat4 umMatrix;
                               uniform vec4 uOriginOffset;
                               uniform float uAspectRatio;

                               in vec4 vPosition;
                               in vec2 texCoordinate;

                               in vec2 aPosition;
                               in vec3 aReferencePosition;
                               in vec4 aTexCoordinate;
                               in vec2 aScale;
                               in float aAlpha;
                               in float aRotation;
                               in uint aStyleIndex;

                               out vec2 v_texCoord;
                               out vec4 v_texCoordInstance;
                               flat out highp uint vStyleIndex;
                               out float v_alpha;

                               void main() {
                                   // See MapPitchedLabelProjection.h: bit 15 selects
                                   // tangent-plane offsets/scales; low bits select style.
                                   if ((aStyleIndex & 32768u) != 0u) {
                                       vec4 anchor = umMatrix * vec4(aReferencePosition + uOriginOffset.xyz, 1.0);
                                       vec3 normal = normalize(anchor.xyz + uFrameUniforms.origin.xyz);
                                       vec3 east = cross(vec3(0.0, 1.0, 0.0), normal);
                                       if (dot(east, east) < 1e-18) {
                                           east = cross(vec3(0.0, 0.0, 1.0), normal);
                                       }
                                       east = normalize(east);
                                       vec3 south = cross(east, normal);
                                       float angle = aRotation * 3.14159265 / 180.0;
                                       vec2 local = aPosition + vec2(vPosition.x * aScale.x, -vPosition.y * aScale.y);
                                       vec2 rotated = vec2(local.x * cos(angle) - local.y * sin(angle),
                                                           local.x * sin(angle) + local.y * cos(angle));
                                       vec3 world = anchor.xyz + normal * (1.0 / 6378137.0)
                                                    + east * rotated.x + south * rotated.y;
                                       vec4 clip = uFrameUniforms.vpMatrix * vec4(world, 1.0);
                                       float mask = float(aAlpha > 0.0 && clip.w > 0.0);
                                       gl_Position = mask > 0.0 ? clip : vec4(-10.0, -10.0, -10.0, -10.0);
                                       v_texCoordInstance = aTexCoordinate;
                                       v_texCoord = texCoordinate;
                                       vStyleIndex = aStyleIndex & 32767u;
                                       v_alpha = aAlpha * mask;
                                       return;
                                   }
                                   float angle = aRotation * 3.14159265 / 180.0;

                                   vec4 newVertex = umMatrix * vec4(aReferencePosition + uOriginOffset.xyz, 1.0);

                                   vec4 earthCenter = uFrameUniforms.vpMatrix * vec4(-uFrameUniforms.origin.xyz, 1.0);
                                   earthCenter = earthCenter / earthCenter.w;
                                   vec4 screenPosition = uFrameUniforms.vpMatrix * newVertex;
                                   screenPosition = screenPosition / screenPosition.w;
                                   float mask = float(aAlpha > 0.0) * float(screenPosition.z - earthCenter.z < 0.0);

                                   // Apply non-uniform scaling first
                                   vec2 pScaled = vec2(vPosition.x * aScale.x, vPosition.y * aScale.y);

                                   // Apply rotation after scaling
                                   float sinAngle = sin(angle) * mask;
                                   float cosAngle = cos(angle) * mask;
                                   vec2 pRot = vec2(pScaled.x * cosAngle - pScaled.y * sinAngle,
                                                    (pScaled.x * sinAngle + pScaled.y * cosAngle) * uAspectRatio);

                                   gl_Position = mix(vec4(-10.0, -10.0, -10.0, -10.0),
                                                     vec4(screenPosition.xy + aPosition.xy + pRot, 0.0, 1.0),
                                                     mask);
                                   v_texCoordInstance = aTexCoordinate;
                                   v_texCoord = texCoordinate;
                                   vStyleIndex = aStyleIndex;
                                   v_alpha = aAlpha * mask;
                               }
                           )
    : OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                  uniform vec4 uOriginOffset;

                                  in vec4 vPosition;
                                  in vec2 texCoordinate;

                                  in vec2 aPosition;
                                  in vec4 aTexCoordinate;
                                  in vec2 aScale;
                                  in float aAlpha;
                                  in float aRotation;
                                  in uint aStyleIndex;

                                  out vec2 v_texCoord;
                                  out vec4 v_texCoordInstance;
                                  flat out highp uint vStyleIndex;
                                  out float v_alpha;

                                  void main() {
                                      float mask = float(aAlpha > 0.0);
                                      float angle = aRotation * 3.14159265 / 180.0;

                                      float sinAngle = sin(angle) * mask;
                                      float cosAngle = cos(angle) * mask;
                                      mat4 model_matrix = mat4(
                                              vec4(cosAngle * aScale.x, -sinAngle * aScale.x, 0.0, 0.0),
                                              vec4(sinAngle * aScale.y, cosAngle * aScale.y, 0.0, 0.0),
                                              vec4(0.0, 0.0, 1.0, 0.0),
                                              vec4(aPosition.xy + uOriginOffset.xy, 1.0, 1.0)
                                      );

                                      mat4 matrix = uFrameUniforms.vpMatrix * model_matrix;

                                      gl_Position = mix(vec4(-10.0, -10.0, -10.0, -10.0), matrix * vPosition, mask);
                                      v_texCoordInstance = aTexCoordinate;
                                      v_texCoord = texCoordinate;
                                      vStyleIndex = aStyleIndex;
                                      v_alpha = aAlpha * mask;
                                  }
    );
}

std::string TextInstancedShaderOpenGl::getFragmentShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision highp float;
                                              struct TextStyle {
                                                  float colorRGBA;
                                                  float haloColorRGBA;
                                                  float haloWidth;
                                                  float haloBlur;
                                              };
                                              // Note: we use vec4 instead of TextStyle for the styles in uTextStyles because having arrays of structs in uniforms
                                              // leads to _very_ slow shader compilation in some WebGL implementations (notably Firefox on MacOS, blocking for many seconds).
                                              layout(std140) uniform TextStyleCollection {
                                                  vec4 styles[) + std::to_string( MAX_NUM_TEXT_STYLES) + OMMShaderCode(];
                                              } uTextStyles;

                                              // MSDF (Multichannel Signed Distance Field) font texture
                                              uniform sampler2D textureSampler;
                                              uniform vec2 textureFactor;
                                              // MSDF font metadata
                                              uniform float distanceRange;

                                              uniform float isHalo; // 0.0 = false, 1.0 = true

                                              in vec2 v_texCoord;
                                              in vec4 v_texCoordInstance;
                                              flat in highp uint vStyleIndex;
                                              in float v_alpha;

                                              out vec4 fragmentColor;

                                              void main() {
                                                  if (v_alpha == 0.0) {
                                                      discard;
                                                  }

                                                  highp int styleIndex = int(vStyleIndex);
                                                  // unpack style vec4 for readability.
                                                  TextStyle style = TextStyle(
                                                      uTextStyles.styles[styleIndex].x,
                                                      uTextStyles.styles[styleIndex].y,
                                                      uTextStyles.styles[styleIndex].z,
                                                      uTextStyles.styles[styleIndex].w
                                                  );

                                                  highp uint colorBits = 0u;
                                                  if (bool(isHalo)) {
                                                      colorBits = floatBitsToUint(style.haloColorRGBA);
                                                  } else {
                                                      colorBits = floatBitsToUint(style.colorRGBA);
                                                  }
                                                  vec4 color = vec4(
                                                          float(colorBits >> 24), // r
                                                          float((colorBits >> 16) & 0xFFu), // g
                                                          float((colorBits >> 8) & 0xFFu), // b
                                                          float(colorBits & 0xFFu) // a
                                                  ) / 255.0;
                                                  color.a *= v_alpha;

                                                  if (color.a == 0.0) {
                                                      discard;
                                                  }

                                                  ) + (projectOntoUnitSphere ? OMMShaderCode(
                                                          vec2 uv = (v_texCoordInstance.xy + v_texCoordInstance.zw * vec2(v_texCoord.x, v_texCoord.y)) * textureFactor;
                                                  ) : OMMShaderCode(
                                                          vec2 uv = (v_texCoordInstance.xy + v_texCoordInstance.zw * vec2(v_texCoord.x, (1.0 - v_texCoord.y))) * textureFactor;
                                                  )) + OMMShaderCode(

                                                  vec4 dist = texture(textureSampler, uv);

                                                  float pseudoDist = max(min(dist.r, dist.g), min(max(dist.r, dist.g), dist.b));
                                                  vec2 unitRange = vec2(distanceRange)/vec2(textureSize(textureSampler, 0));
                                                  vec2 screenTexSize = vec2(1.0)/fwidth(uv);
                                                  // (pseudo-)dist difference corresponding to one screen pixel
                                                  float w = 1.0/max(0.5*dot(unitRange, screenTexSize), 1.0);

                                                  float fillStart = 0.5 - w;
                                                  float fillEnd = 0.5 + w;

                                                  float innerFallOff = smoothstep(fillStart, fillEnd, pseudoDist);

                                                  float edgeAlpha = 0.0;

                                                  if(bool(isHalo)) {
                                                      float haloWidth = style.haloWidth;
                                                      float haloBlur = style.haloBlur;

                                                      if (haloWidth == 0.0 && haloBlur == 0.0) {
                                                          discard;
                                                      }
                                                      float halfHaloBlur = max(min(haloWidth, w), 0.5 * haloBlur);

                                                      float start = max(0.0, fillStart - (haloWidth + halfHaloBlur));
                                                      float end = max(0.0, fillStart - max(0.0, haloWidth - halfHaloBlur));

                                                      float outerFallOff = smoothstep(start, end, pseudoDist);

                                                      // Combination of blurred outer falloff and inverse inner fill falloff
                                                      edgeAlpha = outerFallOff * (1.0 - innerFallOff) * color.a;
                                                  } else {
                                                      edgeAlpha = innerFallOff * color.a;
                                                  }

                                                  fragmentColor = color;
                                                  fragmentColor.a = 1.0;
                                                  fragmentColor *= edgeAlpha;
                                              }
    );
}
std::shared_ptr<ShaderProgramInterface> TextInstancedShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }
