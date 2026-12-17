/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "PolygonPatternGroup2dShaderOpenGl.h"
#include "OpenGlContext.h"
#include "OpenGlHelper.h"

#include <algorithm>
#include <string>
#include <iostream>

PolygonPatternGroup2dShaderOpenGl::PolygonPatternGroup2dShaderOpenGl(bool fadeInPattern, bool projectOntoUnitSphere)
        : projectOntoUnitSphere(projectOntoUnitSphere),
          fadeInPattern(fadeInPattern),
          programName(std::string("UBMAP_PolygonPatternGroup2dShaderOpenGl_") + (projectOntoUnitSphere ? "UnitSphere_" : "") +
                      (fadeInPattern ? "std" : "fade")) {}

std::string PolygonPatternGroup2dShaderOpenGl::getProgramName() { return programName; }

void PolygonPatternGroup2dShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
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

// draped onto the terrain height field, see BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION
static const std::string definitionsPolygonPatternGroupElevation = OMMShaderCode(
    uniform vec4 uTileOrigin;
) + BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION;

std::string PolygonPatternGroup2dShaderOpenGl::getVertexShader() {
    return fadeInPattern ?
           // Fade-In Pattern Shader
           OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                      precision highp float;
           ) + definitionsPolygonPatternGroupElevation + OMMShaderCode(
                                              in vec3 vPosition;
                                              in float vStyleIndex;
                                              in vec2 vPatternPosition;

                                              uniform vec2 uScalingFactor;
                                              uniform vec4 uOriginOffset;
                                              uniform vec3 uPatternOrigin[16];

                                              out vec2 pixelPosition;
                                              out float sidePixelPosition;
                                              out vec3 terrainNormal;
                                              out vec3 terrainUp;
                                              out vec2 heightPosition;
                                              flat out float terrainEnabled;
                                              flat out uint styleIndex;

                                              void main() {
                                                  // fadeInPattern
                                                  int patternStyleIndex = int(floor(vStyleIndex + 0.5));
                                                  styleIndex = uint(patternStyleIndex);
                                                  pixelPosition = (vPatternPosition + uPatternOrigin[patternStyleIndex].xy) / vec2(uFrameUniforms.frameSpecs.x);
                                                  sidePixelPosition = (vPatternPosition.y + uPatternOrigin[patternStyleIndex].z) / uFrameUniforms.frameSpecs.x;
                                                  vec4 position = vec4(vPosition, 1.0) + uOriginOffset;
                                                  vec3 world = vPosition + uTileOrigin.xyz;
                                                  vec3 up = normalize(world);
                                                  vec3 elevation = sphereElevationOffset(world);
                                                  position.xyz += elevation;
                                                  terrainNormal = up;
                                                  if (uTerrainDisplacement.x > 0.5) {
                                                      // Match Metal's smooth, terrain-local blend normal.
                                                      float step = 20.0 / 6378137.0;
                                                      vec3 east = vec3(up.z, 0.0, -up.x) / max(length(up.xz), 0.0001);
                                                      vec3 south = cross(east, up);
                                                      float eastHigh = dot(sphereElevationOffset(up + east * step), up);
                                                      float eastLow = dot(sphereElevationOffset(up - east * step), up);
                                                      float southHigh = dot(sphereElevationOffset(up + south * step), up);
                                                      float southLow = dot(sphereElevationOffset(up - south * step), up);
                                                      terrainNormal = normalize(up - east * ((eastHigh - eastLow) / (2.0 * step))
                                                                                   - south * ((southHigh - southLow) / (2.0 * step)));
                                                  }
                                                  terrainUp = up;
                                                  terrainEnabled = uTerrainDisplacement.x;
                                                  float height = dot(elevation, up) + uTerrainDisplacement.y;
                                                  heightPosition = vec2(height / max(length(up.xz), 0.0001)) / vec2(uFrameUniforms.frameSpecs.x);
                                                  gl_Position = uFrameUniforms.vpMatrix * position;
                                              }
           ) :
           // Default Pattern Shader
           OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                      precision highp float;
           ) + definitionsPolygonPatternGroupElevation + OMMShaderCode(
                                              in vec3 vPosition;
                                              in float vStyleIndex;
                                              in vec2 vPatternPosition;

                                              uniform vec2 uScalingFactor;
                                              uniform vec4 uOriginOffset;
                                              uniform vec3 uPatternOrigin[16];

                                              out vec2 pixelPosition;
                                              out float sidePixelPosition;
                                              out vec3 terrainNormal;
                                              out vec3 terrainUp;
                                              out vec2 heightPosition;
                                              flat out float terrainEnabled;
                                              flat out uint styleIndex;

                                              void main() {
                                                  // DefaultBehavior
                                                  int patternStyleIndex = int(floor(vStyleIndex + 0.5));
                                                  styleIndex = uint(patternStyleIndex);
                                                  pixelPosition = (vPatternPosition + uPatternOrigin[patternStyleIndex].xy) / uScalingFactor;
                                                  sidePixelPosition = (vPatternPosition.y + uPatternOrigin[patternStyleIndex].z) / uScalingFactor.x;
                                                  vec4 position = vec4(vPosition, 1.0) + uOriginOffset;
                                                  vec3 world = vPosition + uTileOrigin.xyz;
                                                  vec3 up = normalize(world);
                                                  vec3 elevation = sphereElevationOffset(world);
                                                  position.xyz += elevation;
                                                  terrainNormal = up;
                                                  if (uTerrainDisplacement.x > 0.5) {
                                                      // Match Metal's smooth, terrain-local blend normal.
                                                      float step = 20.0 / 6378137.0;
                                                      vec3 east = vec3(up.z, 0.0, -up.x) / max(length(up.xz), 0.0001);
                                                      vec3 south = cross(east, up);
                                                      float eastHigh = dot(sphereElevationOffset(up + east * step), up);
                                                      float eastLow = dot(sphereElevationOffset(up - east * step), up);
                                                      float southHigh = dot(sphereElevationOffset(up + south * step), up);
                                                      float southLow = dot(sphereElevationOffset(up - south * step), up);
                                                      terrainNormal = normalize(up - east * ((eastHigh - eastLow) / (2.0 * step))
                                                                                   - south * ((southHigh - southLow) / (2.0 * step)));
                                                  }
                                                  terrainUp = up;
                                                  terrainEnabled = uTerrainDisplacement.x;
                                                  float height = dot(elevation, up) + uTerrainDisplacement.y;
                                                  heightPosition = vec2(height / max(length(up.xz), 0.0001)) / uScalingFactor;
                                                  gl_Position = uFrameUniforms.vpMatrix * position;
                                              }
           );
}

std::string PolygonPatternGroup2dShaderOpenGl::getFragmentShader() {
    return fadeInPattern ?
           // Fade-In Pattern Shader
           OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                      precision highp float;

                                              uniform sampler2D uTextureSampler;
                                              uniform vec2 uTextureFactor;
                                              uniform float textureCoordinates[5 * 16];
                                              uniform float opacities[16];
                                              uniform vec2 uScalingFactor;

                                              in vec2 pixelPosition;
                                              in float sidePixelPosition;
                                              in vec3 terrainNormal;
                                              in vec3 terrainUp;
                                              in vec2 heightPosition;
                                              flat in float terrainEnabled;
                                              flat in uint styleIndex;

                                              uniform bool uDiscardTransparent;
                                              out vec4 fragmentColor;

                                              vec4 samplePattern(vec2 patternPosition) {
                                                  float opacity = opacities[int(styleIndex)];
                                                  if (opacity == 0.0) {
                                                      discard;
                                                  }

                                                  int styleOffset = min(int(styleIndex) * 5, 16 * 5);
                                                  vec2 uvSize =
                                                          vec2(textureCoordinates[styleOffset + 2],
                                                               textureCoordinates[styleOffset + 3]) *
                                                          uTextureFactor;
                                                  vec2 uvOrig = vec2(textureCoordinates[styleOffset],
                                                                     textureCoordinates[styleOffset + 1]) *
                                                                uTextureFactor;
                                                  float combined = textureCoordinates[styleOffset + 4];
                                                  if (combined == 0.0) {
                                                      discard;
                                                  }
                                                  vec2 pixelSize = vec2(mod(combined, 65536.0), floor(combined / 65536.0));
                                                  vec4 resultColor = vec4(0.0, 0.0, 0.0, 0.0);
                                                  float scalingFactorFactor =
                                                          (uScalingFactor.x / uFrameUniforms.frameSpecs.x) - 1.0;
                                                  vec2 spacing = pixelSize * scalingFactorFactor;
                                                  vec2 totalSize = pixelSize + spacing;
                                                  vec2 adjustedPixelPosition = patternPosition + pixelSize * 0.5;
                                                  vec2 uvTot = mod(adjustedPixelPosition, totalSize);

                                                  int yIndex = int(mod(adjustedPixelPosition.y / totalSize.y, 2.0));

                                                  if (yIndex != 0 && uvTot.y <= pixelSize.y) {
                                                      uvTot.x = mod(adjustedPixelPosition.x + totalSize.x * 0.5, totalSize.x);
                                                  }

                                                  if (uvTot.x > pixelSize.x || uvTot.y > pixelSize.y) {
                                                      if (uvTot.x > pixelSize.x && uvTot.y < pixelSize.y) {
                                                          // top right
                                                          vec2 spacingTexSize = vec2(spacing.x, spacing.x);
                                                          float relative = uvTot.y - (pixelSize.y - spacing.x) / 2.0;
                                                          if (relative > 0.0 && relative < spacing.x) {
                                                              float xPos = uvTot.x - pixelSize.x;
                                                              vec2 uv = mod(vec2(xPos, relative) / spacingTexSize + vec2(1.0, 1.0),
                                                                            vec2(1.0, 1.0));

                                                              vec2 texUv = uvOrig + uvSize * vec2(uv.x, uv.y);
                                                              vec4 texColor = texture(uTextureSampler, texUv);
                                                              resultColor = texColor;
                                                          }
                                                      } else {
                                                          uvTot.x = mod(adjustedPixelPosition.x + spacing.x * 0.5, totalSize.x);
                                                          if (uvTot.x > pixelSize.x && uvTot.y > pixelSize.y) {
                                                              // bottom right
                                                              vec2 uv = mod((uvTot - pixelSize) / spacing + vec2(1.0, 1.0),
                                                                            vec2(1.0, 1.0));

                                                              vec2 texUv = uvOrig + uvSize * vec2(uv.x, uv.y);
                                                              vec4 texColor = texture(uTextureSampler, texUv);
                                                              resultColor = texColor;
                                                          } else {
                                                              // bottom left
                                                              vec2 spacingTexSize = vec2(spacing.y, spacing.y);
                                                              float relativeX = uvTot.x - (pixelSize.x - spacing.x) / 2.0;

                                                              if (relativeX > 0.0 && relativeX < spacing.y) {
                                                                  vec2 uv = mod(
                                                                          vec2(relativeX, uvTot.y - pixelSize.y) / spacingTexSize +
                                                                          vec2(1.0, 1.0), vec2(1.0, 1.0));
                                                                  vec2 texUv = uvOrig + uvSize * vec2(uv.x, uv.y);
                                                                  vec4 texColor = texture(uTextureSampler, texUv);
                                                                  resultColor = texColor;
                                                              }
                                                          }
                                                      }
                                                  } else {
                                                      vec2 uv = mod(uvTot / pixelSize + vec2(1.0, 1.0), vec2(1.0, 1.0));
                                                      vec2 texUv = uvOrig + uvSize * vec2(uv.x, uv.y);
                                                      vec4 texColor = texture(uTextureSampler, texUv);
                                                      resultColor = texColor;
                                                  }
                                                  // Bitmap textures (Android and web) are already premultiplied.
                                                  return resultColor * opacity;
                                              }

                                              void main() {
                                                  vec3 weights = vec3(0.0, 0.0, 1.0);
                                                  if (terrainEnabled > 0.5) {
                                                      vec3 up = normalize(terrainUp);
                                                      vec3 east = vec3(up.z, 0.0, -up.x) / max(length(up.xz), 0.0001);
                                                      vec3 south = cross(east, up);
                                                      vec3 normal = normalize(terrainNormal);
                                                      vec3 alignment = abs(vec3(dot(normal, east), dot(normal, south), dot(normal, up)));
                                                      weights = max(alignment - 0.707, vec3(0.0));
                                                      float total = weights.x + weights.y + weights.z;
                                                      // Leave uncovered orientations transparent for this experiment.
                                                      weights /= max(total, 1.0e-6);
                                                  }
                                                  vec4 color = samplePattern(pixelPosition) * weights.z;
                                                  // Keep implicit texture derivatives outside slope-dependent branches.
                                                  if (terrainEnabled > 0.5) {
                                                      color += samplePattern(vec2(sidePixelPosition, heightPosition.y)) * weights.x;
                                                      color += samplePattern(vec2(pixelPosition.x, heightPosition.x)) * weights.y;
                                                  }
                                                  if (uDiscardTransparent && color.a == 0.0) discard;
                                                  fragmentColor = color;
                                              }
           ) :
           // Default Pattern Shader
           OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision highp float;

                                              uniform sampler2D uTextureSampler;
                                              uniform vec2 uTextureFactor;
                                              uniform float textureCoordinates[5 * 16];
                                              uniform float opacities[16];

                                              in vec2 pixelPosition;
                                              in float sidePixelPosition;
                                              in vec3 terrainNormal;
                                              in vec3 terrainUp;
                                              in vec2 heightPosition;
                                              flat in float terrainEnabled;
                                              flat in uint styleIndex;

                                              uniform bool uDiscardTransparent;
                                              out vec4 fragmentColor;

                                              vec4 samplePattern(vec2 patternPosition) {
                                                  float opacity = opacities[int(styleIndex)];
                                                  if (opacity == 0.0) {
                                                      discard;
                                                  }

                                                  int styleOffset = min(int(styleIndex) * 5, 16 * 5);
                                                  vec2 uvSize =
                                                          vec2(textureCoordinates[styleOffset + 2],
                                                               textureCoordinates[styleOffset + 3]) *
                                                          uTextureFactor;
                                                  vec2 uvOrig = vec2(textureCoordinates[styleOffset],
                                                                     textureCoordinates[styleOffset + 1]) *
                                                                uTextureFactor;
                                                  float combined = textureCoordinates[styleOffset + 4];
                                                  if (combined == 0.0) {
                                                      discard;
                                                  }
                                                  vec2 pixelSize = vec2(mod(combined, 65536.0), floor(combined / 65536.0));
                                                  vec2 uv = mod(vec2(mod(patternPosition.x, pixelSize.x),
                                                                     mod(patternPosition.y, pixelSize.y)) / pixelSize +
                                                                vec2(1.0, 1.0), vec2(1.0, 1.0));
                                                  vec2 texUv = uvOrig + uvSize * uv;
                                                  vec4 color = texture(uTextureSampler, texUv);

                                                  // Bitmap textures (Android and web) are already premultiplied.
                                                  return color * opacity;
                                              }

                                              void main() {
                                                  vec3 weights = vec3(0.0, 0.0, 1.0);
                                                  if (terrainEnabled > 0.5) {
                                                      vec3 up = normalize(terrainUp);
                                                      vec3 east = vec3(up.z, 0.0, -up.x) / max(length(up.xz), 0.0001);
                                                      vec3 south = cross(east, up);
                                                      vec3 normal = normalize(terrainNormal);
                                                      vec3 alignment = abs(vec3(dot(normal, east), dot(normal, south), dot(normal, up)));
                                                      weights = max(alignment - 0.707, vec3(0.0));
                                                      float total = weights.x + weights.y + weights.z;
                                                      // Leave uncovered orientations transparent for this experiment.
                                                      weights /= max(total, 1.0e-6);
                                                  }
                                                  vec4 color = samplePattern(pixelPosition) * weights.z;
                                                  // Keep implicit texture derivatives outside slope-dependent branches.
                                                  if (terrainEnabled > 0.5) {
                                                      color += samplePattern(vec2(sidePixelPosition, heightPosition.y)) * weights.x;
                                                      color += samplePattern(vec2(pixelPosition.x, heightPosition.x)) * weights.y;
                                                  }
                                                  if (uDiscardTransparent && color.a == 0.0) discard;
                                                  fragmentColor = color;
                                              }
           );
}

std::shared_ptr<ShaderProgramInterface> PolygonPatternGroup2dShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }
