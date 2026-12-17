/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TessellatedColorShaderOpenGl.h"
#include "OpenGlContext.h"
#include "TessellationSettings.h"

TessellatedColorShaderOpenGl::TessellatedColorShaderOpenGl(bool projectOntoUnitSphere, bool quadMode, bool writeFragmentDepth)
        : ColorShaderOpenGl((projectOntoUnitSphere ? "UBMAP_TessellatedColorShaderUnitSphereOpenGl" : "UBMAP_TessellatedColorShaderOpenGl") +
                            std::string(quadMode ? "Quad" : ""), writeFragmentDepth)
        , quadMode(quadMode)
{}

void TessellatedColorShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);

    int vertexShader = loadShader(GL_VERTEX_SHADER, getVertexShader());
    int controlShader = loadShader(GL_TESS_CONTROL_SHADER, getControlShader());
    int evaluationShader = loadShader(GL_TESS_EVALUATION_SHADER, getEvaluationShader());

#if HARDWARE_TESSELLATION_WIREFRAME_OPENGL
    int geometryShader = loadShader(GL_GEOMETRY_SHADER, getGeometryShader());
#endif

    int fragmentShader = loadShader(GL_FRAGMENT_SHADER, getFragmentShader(), 1.0f, writeFragmentDepth);

    GLuint program = glCreateProgram();
    glAttachShader(program, vertexShader);
    glDeleteShader(vertexShader);
    glAttachShader(program, controlShader);
    glDeleteShader(controlShader);
    glAttachShader(program, evaluationShader);
    glDeleteShader(evaluationShader);
    glAttachShader(program, fragmentShader);
    glDeleteShader(fragmentShader);

#if HARDWARE_TESSELLATION_WIREFRAME_OPENGL
    glAttachShader(program, geometryShader);
    glDeleteShader(geometryShader);
#endif

    glLinkProgram(program);

    checkGlProgramLinking(program);

    openGlContext->storeProgram(TessellatedColorShaderOpenGl::getProgramName(), program);
}

std::string TessellatedColorShaderOpenGl::getVertexShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                        in vec4 vPosition;
                                        in vec2 vFrameCoord;
                                        out vec2 c_framecoord;

                                        void main() {
                                            gl_Position = vPosition;
                                            c_framecoord = vFrameCoord;
                                        }
    );
}

std::string TessellatedColorShaderOpenGl::getControlShader() {
    if (quadMode) {
        return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                            layout (vertices = 4) out;
                                            uniform int uSubdivisionFactor;
                                            in vec2 c_framecoord[];
                                            out vec2 e_framecoord[];

                                            void main() {
                                                gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
                                                e_framecoord[gl_InvocationID] = c_framecoord[gl_InvocationID];
                                                if (gl_InvocationID == 0) {
                                                    float tessFactor = float(uSubdivisionFactor);
                                                    gl_TessLevelOuter[0] = tessFactor;
                                                    gl_TessLevelOuter[1] = tessFactor;
                                                    gl_TessLevelOuter[2] = tessFactor;
                                                    gl_TessLevelOuter[3] = tessFactor;
                                                    gl_TessLevelInner[0] = tessFactor;
                                                    gl_TessLevelInner[1] = tessFactor;
                                                }
                                            }
               );
    }
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                        layout (vertices = 3) out;

                                        uniform int uSubdivisionFactor;

                                        in vec2 c_framecoord[];
                                        out vec2 e_framecoord[];

                                        void main()
                                        {
                                            gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
                                            e_framecoord[gl_InvocationID] = c_framecoord[gl_InvocationID];

                                            if (gl_InvocationID == 0)
                                            {
                                                float tessFactor = float(uSubdivisionFactor);

                                                gl_TessLevelOuter[0] = tessFactor;
                                                gl_TessLevelOuter[1] = tessFactor;
                                                gl_TessLevelOuter[2] = tessFactor;

                                                gl_TessLevelInner[0] = tessFactor;
                                            }
                                        }
           );
}

std::string TessellatedColorShaderOpenGl::getEvaluationShader() {
    if (quadMode) {
        return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                            layout(quads, equal_spacing, cw) in;
                                            uniform mat4 umMatrix;
                                            uniform vec4 uOriginOffset;
                                            uniform vec4 uOrigin;
                                            uniform bool uIs3d;
                                            uniform bool uWebMercator;
        ) + TERRAIN_FIELD_DEFINITION + MERCATOR_INTERPOLATION_DEFINITION + TERRAIN_PATCH_FIELD_COORDINATE_DEFINITION + OMMShaderCode(
                                            in vec2 e_framecoord[];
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
                                                float x = sin(coordinate.y) * cos(coordinate.x) - origin.x;
                                                float y = cos(coordinate.y) - origin.y;
                                                float z = -sin(coordinate.x) * sin(coordinate.y) - origin.z;
                                                return vec4(x, y, z, 0.0);
                                            }

                                            void main() {
                                                vec2 uv = gl_TessCoord.xy;
                                                vec4 position = bilerp(gl_in[0].gl_Position, gl_in[1].gl_Position,
                                                                        gl_in[2].gl_Position, gl_in[3].gl_Position, uv);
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
                                            }
           );
    }
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                        layout(triangles, equal_spacing, ccw) in;

                                        uniform mat4 umMatrix;
                                        uniform vec4 uOriginOffset;
                                        uniform vec4 uOrigin;
                                        uniform bool uIs3d;
    ) + TERRAIN_FIELD_DEFINITION + OMMShaderCode(
                                        in vec2 e_framecoord[];

                                        const float BlendScale = 1000.0;
                                        const float BlendOffset = 0.01;

                                        vec2 baryinterp(vec2 c0, vec2 c1, vec2 c2, vec3 bary) {
                                            return c0 * bary.x + c1 * bary.y + c2 * bary.z;
                                        }

                                        vec4 baryinterp(vec4 c0, vec4 c1, vec4 c2, vec3 bary) {
                                            return c0 * bary.x + c1 * bary.y + c2 * bary.z;
                                        }

                                        vec4 transform(vec2 coordinate, vec4 origin) {
                                            float x = 1.0 * sin(coordinate.y) * cos(coordinate.x) - origin.x;
                                            float y = 1.0 * cos(coordinate.y) - origin.y;
                                            float z = -1.0 * sin(coordinate.y) * sin(coordinate.x) - origin.z;
                                            return vec4(x, y, z, 0.0);
                                        }

                                        void main() {
                                            vec3 bary = gl_TessCoord.xyz;

                                            vec4 p0 = gl_in[0].gl_Position;
                                            vec4 p1 = gl_in[1].gl_Position;
                                            vec4 p2 = gl_in[2].gl_Position;
                                            vec4 position = baryinterp(p0, p1, p2, bary);

                                            if (uIs3d) {
                                                vec2 f0 = e_framecoord[0];
                                                vec2 f1 = e_framecoord[1];
                                                vec2 f2 = e_framecoord[2];
                                                vec2 frameCoord = baryinterp(f0, f1, f2, bary);

                                                vec4 bent = transform(frameCoord, uOrigin) - uOriginOffset;
                                                float blend = clamp(length(uOriginOffset) * BlendScale - BlendOffset, 0.0, 1.0);
                                                position = mix(position, bent, blend);

                                                if (uTerrainDisplacement.x > 0.5) {
                                                    vec3 surfaceNormal = normalize(position.xyz + uOrigin.xyz + uOriginOffset.xyz);
                                                    // interpolate window-relative corners, see quadPatchFieldCoordinate
                                                    highp vec2 fieldCoord = baryinterp(terrainFieldRelative(f0), terrainFieldRelative(f1),
                                                                                       terrainFieldRelative(f2), bary);
                                                    position.xyz += surfaceNormal * drapedElevationRelative(fieldCoord);
                                                }
                                            }

                                            gl_Position = uFrameUniforms.vpMatrix * ((umMatrix * vec4(position.xyz, 1.0)) + uOriginOffset);
                                        }
   );
}

#if HARDWARE_TESSELLATION_WIREFRAME_OPENGL
std::string TessellatedColorShaderOpenGl::getGeometryShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                        layout(triangles) in;
                                        layout(line_strip, max_vertices = 6) out;

                                        void edgeLine(int a, int b) {
                                            gl_Position = gl_in[a].gl_Position;
                                            EmitVertex();

                                            gl_Position = gl_in[b].gl_Position;
                                            EmitVertex();

                                            EndPrimitive();
                                        }

                                        void main() {
                                            edgeLine(0, 1);
                                            edgeLine(1, 2);
                                            edgeLine(2, 0);
                                        }
    );
}
#endif
