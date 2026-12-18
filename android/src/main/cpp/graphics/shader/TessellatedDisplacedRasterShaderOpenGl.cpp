/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TessellatedDisplacedRasterShaderOpenGl.h"

TessellatedDisplacedRasterShaderOpenGl::TessellatedDisplacedRasterShaderOpenGl(bool projectOntoUnitSphere, bool visualizeSampling)
    : TessellatedRasterShaderOpenGl((projectOntoUnitSphere ? "UBMAP_TessellatedDisplacedRasterShaderUnitSphereOpenGl"
                                                           : "UBMAP_TessellatedDisplacedRasterShaderOpenGl") +
                                        std::string(visualizeSampling ? "SamplingVisualization" : ""),
                                    visualizeSampling, false, true)
    , visualizeSampling(visualizeSampling) {
    clipPositionScale = terrainClipPositionScale;
}

TessellatedDisplacedRasterShaderOpenGl::TessellatedDisplacedRasterShaderOpenGl(const std::string &programName)
    : TessellatedRasterShaderOpenGl(programName, false, false, true)
    , visualizeSampling(false) {}

std::string TessellatedDisplacedRasterShaderOpenGl::getFragmentShader() {
    if (visualizeSampling) {
        return OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision highp float;
                                      uniform sampler2D textureSampler;
                                      in vec2 v_texcoord;
                                      in vec2 v_tilecoord;
                                      out vec4 fragmentColor;

                                      void main() {
                                          vec2 textureDimensions = vec2(textureSize(textureSampler, 0));
                                          vec2 texelsPerScreenPixelX = dFdx(v_texcoord) * textureDimensions;
                                          vec2 texelsPerScreenPixelY = dFdy(v_texcoord) * textureDimensions;
                                          float texelsPerScreenPixel = max(length(texelsPerScreenPixelX), length(texelsPerScreenPixelY));
                                          float samplingLevel = log2(max(texelsPerScreenPixel, 1e-6));
                                          float mismatch = clamp(abs(samplingLevel) / 4.0, 0.0, 1.0);
                                          vec3 oneToOne = vec3(0.0, 1.0, 0.0);
                                          vec3 mismatchColor = samplingLevel > 0.0 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 0.0, 1.0);
                                          vec3 samplingColor = mix(oneToOne, mismatchColor, mismatch);

                                          vec2 distanceToEdge = min(v_tilecoord, 1.0 - v_tilecoord);
                                          vec2 edgeWidth = max(abs(dFdx(v_tilecoord)) + abs(dFdy(v_tilecoord)), vec2(1e-6));
                                          float edgeDistancePixels = min(distanceToEdge.x / edgeWidth.x, distanceToEdge.y / edgeWidth.y);
                                          float borderOpacity = smoothstep(0.0, 1.0, edgeDistancePixels);
                                          fragmentColor = vec4(samplingColor * borderOpacity, 1.0);
                                      });
    }

    return TessellatedRasterShaderOpenGl::getFragmentShader();
}

std::string TessellatedDisplacedRasterShaderOpenGl::getEvaluationShader() {
    if (texturedPolygonMode) return TessellatedRasterShaderOpenGl::getEvaluationShader();
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                        layout(quads, equal_spacing, cw) in;

                                        uniform mat4 umMatrix;
                                        uniform vec4 uOriginOffset;
                                        uniform vec4 uOrigin;
                                        uniform bool uIs3d;
                                        uniform bool uWebMercator;
    ) + TERRAIN_FIELD_DEFINITION + MERCATOR_INTERPOLATION_DEFINITION + TERRAIN_PATCH_FIELD_COORDINATE_DEFINITION + OMMShaderCode(
                                        in vec2 e_framecoord[];
                                        in vec2 e_texcoord[];
#if HARDWARE_TESSELLATION_WIREFRAME_OPENGL
                                        out vec2 g_texcoord;
                                        out vec2 g_tilecoord;
#else
                                        out vec2 v_texcoord;
                                        out vec2 v_tilecoord;
#endif
                                        const float BlendScale = 100.0;
                                        const float BlendOffset = 0.01;

                                        vec2 bilerp(vec2 c00, vec2 c01, vec2 c10, vec2 c11, vec2 uv) {
                                            vec2 c0 = mix(c00, c01, uv.x);
                                            vec2 c1 = mix(c10, c11, uv.x);
                                            return mix(c0, c1, uv.y);
                                        }

                                        vec4 bilerp(vec4 c00, vec4 c01, vec4 c10, vec4 c11, vec2 uv) {
                                            vec4 c0 = mix(c00, c01, uv.x);
                                            vec4 c1 = mix(c10, c11, uv.x);
                                            return mix(c0, c1, uv.y);
                                        }

                                        vec4 transform(vec2 coordinate, vec4 origin) {
                                            float x = 1.0 * sin(coordinate.y) * cos(coordinate.x) - origin.x;
                                            float y = 1.0 * cos(coordinate.y) - origin.y;
                                            float z = -1.0 * sin(coordinate.y) * sin(coordinate.x) - origin.z;
                                            return vec4(x, y, z, 0.0);
                                        }

                                        void main() {
                                            vec2 uv = gl_TessCoord.xy;

                                            vec4 p00 = gl_in[0].gl_Position;
                                            vec4 p01 = gl_in[1].gl_Position;
                                            vec4 p10 = gl_in[2].gl_Position;
                                            vec4 p11 = gl_in[3].gl_Position;
                                            vec4 position = bilerp(p00, p01, p10, p11, uv);

                                            vec2 t00 = e_texcoord[0];
                                            vec2 t01 = e_texcoord[1];
                                            vec2 t10 = e_texcoord[2];
                                            vec2 t11 = e_texcoord[3];
                                            vec2 texCoord = bilerp(t00, t01, t10, t11, uv);

                                            if (uIs3d) {
                                                vec2 f00 = e_framecoord[0];
                                                vec2 f01 = e_framecoord[1];
                                                vec2 f10 = e_framecoord[2];
                                                vec2 f11 = e_framecoord[3];
                                                vec2 frameCoord = bilerp(f00, f01, f10, f11, uv);
                                                if (uWebMercator) {
                                                    frameCoord.y = mercatorInterpolatedTheta(vec4(f00.y, f01.y, f10.y, f11.y), mercatorBilerpWeights(uv));
                                                }

                                                vec4 bent = transform(frameCoord, uOrigin) - uOriginOffset;
                                                float blend = clamp(length(uOriginOffset) * BlendScale - BlendOffset, 0.0, 1.0);
                                                position = mix(position, bent, blend);

                                                if (uTerrainDisplacement.x > 0.5) {
                                                    vec3 surfaceNormal = normalize(position.xyz + uOrigin.xyz + uOriginOffset.xyz);
                                                    highp vec2 fieldCoord = quadPatchFieldCoordinate(f00, f01, f10, f11, uv, uWebMercator);
                                                    position.xyz += surfaceNormal * drapedElevationRelative(fieldCoord);
                                                }
                                            }

                                            gl_Position = uFrameUniforms.vpMatrix * ((umMatrix * vec4(position.xyz, 1.0)) + uOriginOffset);
#if HARDWARE_TESSELLATION_WIREFRAME_OPENGL
                                            g_texcoord = texCoord;
                                            g_tilecoord = uv;
#else
                                            v_texcoord = texCoord;
                                            v_tilecoord = uv;
#endif
                                        }
   );
}
