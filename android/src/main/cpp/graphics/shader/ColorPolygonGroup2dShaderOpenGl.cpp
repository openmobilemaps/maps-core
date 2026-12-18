/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "ColorPolygonGroup2dShaderOpenGl.h"
#include "OpenGlContext.h"
#include "OpenGlHelper.h"
#include "ColorPolygonGroup2dShaderOpenGl.h"
#include "TessellationSettings.h"
#include <cmath>
#include <cstring>

ColorPolygonGroup2dShaderOpenGl::ColorPolygonGroup2dShaderOpenGl(bool isStriped, bool projectOntoUnitSphere, bool extruded)
        : ColorPolygonGroup2dShaderOpenGl(isStriped, projectOntoUnitSphere, extruded, false) {}

ColorPolygonGroup2dShaderOpenGl::ColorPolygonGroup2dShaderOpenGl(bool isStriped, bool projectOntoUnitSphere, bool extruded, bool patterned)
        : extruded(extruded), patterned(patterned), isStriped(isStriped),
          useTessellation(projectOntoUnitSphere && HARDWARE_TESSELLATION_SUPPORTED),
          isUnitSphere(projectOntoUnitSphere),
          programName(std::string("UBMAP_ColorPolygonGroupShaderOpenGl_")
                      + (extruded ? "Extrusion_" : "") + (patterned ? "Pattern_" : "")
                      + (projectOntoUnitSphere ? (useTessellation ? "TessellatedUnitSphere_" : "UnitSphere_") : "")
                      + (isStriped ? "striped" : "std")) {
    this->polygonStyles.resize(sizeStyleValuesArray);
    this->patternOffsets.resize(MAX_NUM_STYLES, 0.0f);
}

std::shared_ptr<ShaderProgramInterface> ColorPolygonGroup2dShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }

std::string ColorPolygonGroup2dShaderOpenGl::getProgramName() { return programName; }

void ColorPolygonGroup2dShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
    std::shared_ptr<OpenGlContext> openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    // prepare shaders and OpenGL program
    int vertexShader = loadShader(GL_VERTEX_SHADER, getVertexShader());
    int fragmentShader = loadShader(GL_FRAGMENT_SHADER, getFragmentShader());
#if HARDWARE_TESSELLATION_SUPPORTED
    int tessellationControlShader = 0;
    int tessellationEvaluationShader = 0;
    if (useTessellation) {
        tessellationControlShader = loadShader(GL_TESS_CONTROL_SHADER, getTessellationControlShader());
        tessellationEvaluationShader = loadShader(GL_TESS_EVALUATION_SHADER, getTessellationEvaluationShader());
    }
#endif

    int program = glCreateProgram();       // create empty OpenGL Program

    glAttachShader(program, vertexShader); // add the vertex shader to program

    glDeleteShader(vertexShader);
#if HARDWARE_TESSELLATION_SUPPORTED
    if (useTessellation) {
        glAttachShader(program, tessellationControlShader);
        glDeleteShader(tessellationControlShader);
        glAttachShader(program, tessellationEvaluationShader);
        glDeleteShader(tessellationEvaluationShader);
    }
#endif
    glAttachShader(program, fragmentShader); // add the fragment shader to program
    glDeleteShader(fragmentShader);

    glLinkProgram(program); // create OpenGL program executables
    checkGlProgramLinking(program);

    openGlContext->storeProgram(programName, program);

    GLuint blockIdx = glGetUniformBlockIndex(program, "PolygonStyleCollection");
    if (blockIdx == GL_INVALID_INDEX) {
        LogError <<= "Uniform block PolygonStyleCollection not found";
    }
    glUniformBlockBinding(program, blockIdx, STYLE_UBO_BINDING);
}

void ColorPolygonGroup2dShaderOpenGl::setupGlObjects(const std::shared_ptr<::OpenGlContext> &context) {
    if (polygonStyleBuffer == 0) {
        glGenBuffers(1, &polygonStyleBuffer);
        glBindBuffer(GL_UNIFORM_BUFFER, polygonStyleBuffer);
        // maximum number of polygonStyles and numStyles, padded to 16 byte alignment
        glBufferData(GL_UNIFORM_BUFFER, sizeStyleValuesArray * sizeof(GLfloat) + sizeof(GLint) + 3 * sizeof(GLint), nullptr,
                     GL_DYNAMIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }
}

void ColorPolygonGroup2dShaderOpenGl::clearGlObjects() {
    if (polygonStyleBuffer > 0) {
        std::lock_guard<std::recursive_mutex> lock(styleMutex);
        polygonStyleBuffer = 0;
        stylesUpdated = true;
        glDeleteBuffers(1, &polygonStyleBuffer);
    }
}

void ColorPolygonGroup2dShaderOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);

    glBindBufferBase(GL_UNIFORM_BUFFER, STYLE_UBO_BINDING, polygonStyleBuffer);

    {
        std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
        if (stylesUpdated) {
            stylesUpdated = false;
            glBindBuffer(GL_UNIFORM_BUFFER, polygonStyleBuffer);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, numStyles * sizeStyleValues * sizeof(GLfloat), &polygonStyles[0]);
            glBufferSubData(GL_UNIFORM_BUFFER, MAX_NUM_STYLES * sizeStyleValues * sizeof(GLfloat), sizeof(GLint), &numStyles);
            glBindBuffer(GL_UNIFORM_BUFFER, 0);
        }
        if (patternOffsetsUpdated) {
            patternOffsetsUpdated = false;
            if (program != GL_INVALID_INDEX) {
                int patternOffsetsHandle = glGetUniformLocation(program, "uPatternOffsets");
                if (patternOffsetsHandle >= 0) {
                    glUniform1fv(patternOffsetsHandle, MAX_NUM_STYLES, patternOffsets.data());
                }
            }
        }
    }
}

bool ColorPolygonGroup2dShaderOpenGl::isRenderable() {
    std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
    return numStyles > 0;
}

void ColorPolygonGroup2dShaderOpenGl::setStyles(const ::SharedBytes & styles) {
    {
        std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
        if (styles.elementCount > 0) {
            std::memcpy(this->polygonStyles.data(), (void *) styles.address,
                    styles.elementCount * styles.bytesPerElement);
        }

        this->numStyles = styles.elementCount;
        stylesUpdated = true;
    }
}

void ColorPolygonGroup2dShaderOpenGl::setPatternTileOrigin(const ::Vec3D &tileOrigin, double scaleFactor) {
    if (!isStriped) {
        return;
    }

    std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
    const double originSum = tileOrigin.x + tileOrigin.y;
    for (int i = 0; i < MAX_NUM_STYLES; i++) {
        double offset = 0.0;
        if (i < numStyles && scaleFactor > 0.0) {
            const double totalPx = (double) polygonStyles[i * sizeStyleValues + 5] +
                                   (double) polygonStyles[i * sizeStyleValues + 6];
            const double period = totalPx * scaleFactor;
            if (period > 0.0) {
                offset = originSum - std::floor(originSum / period) * period;
            }
        }
        patternOffsets[i] = (GLfloat) offset;
    }
    patternOffsetsUpdated = true;
}

std::string ColorPolygonGroup2dShaderOpenGl::getPolygonStylesUBODefinition(bool isStriped) {
    if (isStriped) {
        return OMMShaderCode(
                struct StripedPolygonStyle {
                    float colorR; // 0
                    float colorG; // 1
                    float colorB; // 2
                    float colorA; // 3
                    float opacity; // 4
                    float stripeWidth; // 5
                    float gapWidth; // 6
                    float fadeInPattern; // 7
                }; // padded to 8 floats

                layout (std140) uniform PolygonStyleCollection {
                    StripedPolygonStyle polygonStyles[) + std::to_string(MAX_NUM_STYLES) + OMMShaderCode(];
                    lowp int numStyles;
                    // padding
                } uPolygonStyles;
        );
    } else {
        return OMMShaderCode(
                struct PolygonStyle {
                    float colorR; // 0
                    float colorG; // 1
                    float colorB; // 2
                    float colorA; // 3
                    float opacity; // 4
                    float height;
                ) + (extruded ? OMMShaderCode(float gradient; float flatAlignment; float rounded;) : std::string()) + (patterned ? OMMShaderCode(
                    float padding0; float padding1; float padding2;
                    vec4 patternRect; vec2 patternSize; float pattern; float patternPadding;
                ) : std::string()) + OMMShaderCode(
                }; // padded to 8 floats

                layout (std140) uniform PolygonStyleCollection {
                    PolygonStyle polygonStyles[) + std::to_string(MAX_NUM_STYLES) + OMMShaderCode(];
                    lowp int numStyles;
                    // padding
                } uPolygonStyles;
        );
    }
}

// draped onto the terrain height field, see BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION
static const std::string definitionsPolygonGroupElevation = OMMShaderCode(
    uniform vec4 uTileOrigin;
) + BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION;

static std::string extrusionInputs(bool patterned) { return OMMShaderCode(
    in vec3 vPosition; in float vStyleIndex;
    in vec4 vNormalLevel; in vec4 vInsetDrop; in vec4 vAnchorUp;
) + (patterned ? OMMShaderCode(in vec4 vPattern;) : OMMShaderCode(const vec4 vPattern = vec4(0);)); }
static std::string extrusionOutputs(bool patterned) { return OMMShaderCode(
    flat out int styleIndex; out vec3 extrusionNormal; out vec2 gradientPosition;
) + (patterned ? OMMShaderCode(out vec2 patternPosition;) : std::string()); }
static std::string extrusionPosition(bool patterned) { return OMMShaderCode(
    uniform vec4 uOriginOffset;
    void projectExtrusion(vec3 local, vec4 normalLevel, vec4 insetDrop, vec4 anchorUp, vec4 pattern,
                          float height, float alignment, float rounded, bool sphere) {
        local += insetDrop.xyz * rounded;
        vec3 world = local + uTileOrigin.xyz;
        vec3 up = sphere ? normalize(world) : vec3(0, 0, 1);
        if (sphere) {
            float delta = dot(local, local) + 2.0 * dot(local, uTileOrigin.xyz);
            float radius = sqrt(1.0 + delta);
            local += world * (-delta / (radius * (1.0 + radius)));
        }
        float elevation = 0.0;
        float terrain = dot(sphereElevationOffset(world), up);
        float reference = dot(sphereElevationOffset(anchorUp.xyz), normalize(anchorUp.xyz));
        elevation = mix(terrain, reference, alignment);
        vec4 position = vec4(local + up * (elevation + height - insetDrop.w * rounded), 1) + uOriginOffset;
        gl_Position = uFrameUniforms.vpMatrix * position;
        extrusionNormal = normalLevel.xyz + up * anchorUp.w;
        gradientPosition = vec2((height - insetDrop.w * rounded) * (sphere ? 6378137.0 : 1.0), anchorUp.w);
    ) + (patterned ? OMMShaderCode(patternPosition = pattern.xy + vec2(0, -gradientPosition.x * pattern.z);) : std::string()) + OMMShaderCode(
    }
); }

std::string ColorPolygonGroup2dShaderOpenGl::getVertexShader() {
    if (extruded) {
        if (useTessellation) return OMMVersionedGlesShaderCode(320 es, 300 es, precision highp float;)
            + extrusionInputs(patterned) + OMMShaderCode(
                flat out int c_styleIndex; out vec2 c_uv;
                out vec4 c_normalLevel; out vec4 c_insetDrop; out vec4 c_anchorUp;
            ) + (patterned ? OMMShaderCode(out vec4 c_pattern;) : std::string()) + OMMShaderCode(
                void main() {
                    gl_Position = vec4(vPosition, 1);
                    c_styleIndex = int(vStyleIndex); c_uv = vPosition.xy;
                    c_normalLevel = vNormalLevel; c_insetDrop = vInsetDrop; c_anchorUp = vAnchorUp;
                ) + (patterned ? OMMShaderCode(c_pattern = vPattern;) : std::string()) + OMMShaderCode(
                });
        return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es, precision highp float;)
            + getPolygonStylesUBODefinition(false) + definitionsPolygonGroupElevation
            + extrusionInputs(patterned) + extrusionOutputs(patterned) + extrusionPosition(patterned)
            + std::string(isUnitSphere ? "const bool sphereMode = true;" : "const bool sphereMode = false;") + OMMShaderCode(
                void main() {
                    styleIndex = clamp(int(vStyleIndex), 0, max(0, uPolygonStyles.numStyles - 1));
                    PolygonStyle style = uPolygonStyles.polygonStyles[styleIndex];
                    PolygonStyle base = uPolygonStyles.polygonStyles[styleIndex + 1];
                    projectExtrusion(vPosition, vNormalLevel, vInsetDrop, vAnchorUp, vPattern,
                        mix(base.height, style.height, vNormalLevel.w), mix(base.flatAlignment, style.flatAlignment, vNormalLevel.w), style.rounded, sphereMode); });
    }

    if (useTessellation) {
        return OMMVersionedGlesShaderCode(320 es, 300 es,
                precision highp float;
        ) + getPolygonStylesUBODefinition(isStriped)
          + (isStriped ? OMMShaderCode(uniform float uPatternOffsets[16];) : std::string()) + OMMShaderCode(
                in vec3 vPosition;
                in float vStyleIndex;

                flat out int c_styleIndex;
                out vec2 c_uv;

                void main() {
                    gl_Position = vec4(vPosition, 1.0);
                    c_styleIndex = clamp(int(floor(vStyleIndex + 0.5)), 0, uPolygonStyles.numStyles - 1);
                    c_uv = vPosition.xy;
        ) + (isStriped ? OMMShaderCode(c_uv.x += uPatternOffsets[c_styleIndex];) : std::string()) + OMMShaderCode(
                }
        );
    }

    return isStriped ? OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                // Striped Shader
                precision highp float;

                ) + getPolygonStylesUBODefinition(isStriped) + definitionsPolygonGroupElevation + OMMShaderCode(

                uniform vec4 uOriginOffset;

                in vec3 vPosition;
                in float vStyleIndex;

                flat out int styleIndex;
                out vec2 uv;

                uniform float uPatternOffsets[16];

                void main() {
                    vec4 position = vec4(vPosition, 1.0) + uOriginOffset;
                    position.xyz += sphereElevationOffset(vPosition + uTileOrigin.xyz);
                    gl_Position = uFrameUniforms.vpMatrix * position;

                    styleIndex = clamp(int(floor(vStyleIndex + 0.5)), 0, uPolygonStyles.numStyles - 1);
                    uv = vPosition.xy + vec2(uPatternOffsets[styleIndex], 0.0);
                }
            ) : OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                // Default Color Shader
                precision highp float;

                ) + getPolygonStylesUBODefinition(isStriped) + definitionsPolygonGroupElevation + OMMShaderCode(

                uniform vec4 uOriginOffset;

                in vec3 vPosition;
                in float vStyleIndex;

                flat out int styleIndex;


                void main() {
                    vec4 position = vec4(vPosition, 1.0) + uOriginOffset;
                    position.xyz += sphereElevationOffset(vPosition + uTileOrigin.xyz);
                    gl_Position = uFrameUniforms.vpMatrix * position;

                    styleIndex = clamp(int(floor(vStyleIndex + 0.5)), 0, uPolygonStyles.numStyles - 1);
                });
}

std::string ColorPolygonGroup2dShaderOpenGl::getTessellationControlShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
            precision highp float;

            layout(vertices = 3) out;

            flat in int c_styleIndex[];
            in vec2 c_uv[];
            flat out int e_styleIndex[];
            out vec2 e_uv[];

        ) + (extruded ? OMMShaderCode(
            in vec4 c_normalLevel[]; in vec4 c_insetDrop[]; in vec4 c_anchorUp[];
            out vec4 e_normalLevel[]; out vec4 e_insetDrop[]; out vec4 e_anchorUp[];
        ) : std::string()) + (patterned ? OMMShaderCode(in vec4 c_pattern[]; out vec4 e_pattern[];) : std::string()) + OMMShaderCode(
            void main() {
        ) + (extruded ? OMMShaderCode(
                e_normalLevel[gl_InvocationID] = c_normalLevel[gl_InvocationID];
                e_insetDrop[gl_InvocationID] = c_insetDrop[gl_InvocationID];
                e_anchorUp[gl_InvocationID] = c_anchorUp[gl_InvocationID];
        ) : std::string()) + (patterned ? OMMShaderCode(
                e_pattern[gl_InvocationID] = c_pattern[gl_InvocationID];
        ) : std::string()) + OMMShaderCode(
                gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
                e_styleIndex[gl_InvocationID] = c_styleIndex[gl_InvocationID];
                e_uv[gl_InvocationID] = c_uv[gl_InvocationID];

                if (gl_InvocationID == 0) {
                    // Corresponds to the largest CPU-subdivided edge (2π / 2^4)
                    // refined by the previous maximum hardware factor (2^5).
                    const float targetChordLength = 0.0122717693;
                    float edge0 = clamp(ceil(length(gl_in[1].gl_Position.xyz - gl_in[2].gl_Position.xyz)
                                                   / targetChordLength), 1.0, 32.0);
                    float edge1 = clamp(ceil(length(gl_in[2].gl_Position.xyz - gl_in[0].gl_Position.xyz)
                                                   / targetChordLength), 1.0, 32.0);
                    float edge2 = clamp(ceil(length(gl_in[0].gl_Position.xyz - gl_in[1].gl_Position.xyz)
                                                   / targetChordLength), 1.0, 32.0);
                    gl_TessLevelOuter[0] = edge0;
                    gl_TessLevelOuter[1] = edge1;
                    gl_TessLevelOuter[2] = edge2;
                    gl_TessLevelInner[0] = max(edge0, max(edge1, edge2));
                }
            }
    );
}

std::string ColorPolygonGroup2dShaderOpenGl::getTessellationEvaluationShader() {
    if (extruded) return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
        precision highp float;
        layout(triangles, equal_spacing, ccw) in;
        flat in int e_styleIndex[]; in vec2 e_uv[];
        in vec4 e_normalLevel[]; in vec4 e_insetDrop[]; in vec4 e_anchorUp[];
    ) + (patterned ? OMMShaderCode(in vec4 e_pattern[];) : std::string()) + OMMShaderCode(
    ) + getPolygonStylesUBODefinition(false) + definitionsPolygonGroupElevation + extrusionOutputs(patterned) + extrusionPosition(patterned) + OMMShaderCode(
        void main() {
            vec3 local = vec3(0);
            vec4 normalLevel = vec4(0), insetDrop = vec4(0), anchorUp = vec4(0), pattern = vec4(0);
            float height = 0.0, alignment = 0.0;
            for (int i = 0; i < 3; ++i) {
                float weight = gl_TessCoord[i];
                local += gl_in[i].gl_Position.xyz * weight;
                normalLevel += e_normalLevel[i] * weight;
                insetDrop += e_insetDrop[i] * weight;
                anchorUp += e_anchorUp[i] * weight;
            ) + (patterned ? OMMShaderCode(pattern += e_pattern[i] * weight;) : std::string()) + OMMShaderCode(
                height += mix(uPolygonStyles.polygonStyles[int(e_styleIndex[i]) + 1].height, uPolygonStyles.polygonStyles[int(e_styleIndex[i])].height, e_normalLevel[i].w) * weight;
                alignment += mix(uPolygonStyles.polygonStyles[int(e_styleIndex[i]) + 1].flatAlignment, uPolygonStyles.polygonStyles[int(e_styleIndex[i])].flatAlignment, e_normalLevel[i].w) * weight;
            }
            styleIndex = int(e_styleIndex[0]);
            projectExtrusion(local, normalLevel, insetDrop, anchorUp, pattern, height, alignment,
                uPolygonStyles.polygonStyles[styleIndex].rounded, true);
        });

    const std::string outputs = isStriped ? OMMShaderCode(
            flat out int styleIndex;
            out vec2 uv;
        ) : OMMShaderCode(
            flat out int styleIndex;
        );
    const std::string stripedAssignment = isStriped ? OMMShaderCode(
            uv = e_uv[0] * barycentricPosition.x
               + e_uv[1] * barycentricPosition.y
               + e_uv[2] * barycentricPosition.z;
        ) : std::string();

    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
            precision highp float;

            layout(triangles, equal_spacing, ccw) in;

            uniform vec4 uOriginOffset;

            flat in int e_styleIndex[];
            in vec2 e_uv[];
        ) + getPolygonStylesUBODefinition(isStriped) + definitionsPolygonGroupElevation + outputs
        + OMMShaderCode(
            void main() {
                vec3 barycentricPosition = gl_TessCoord.xyz;
                vec3 localPosition =
                    gl_in[0].gl_Position.xyz * barycentricPosition.x
                    + gl_in[1].gl_Position.xyz * barycentricPosition.y
                    + gl_in[2].gl_Position.xyz * barycentricPosition.z;

                vec3 worldPosition = localPosition + uTileOrigin.xyz;
                float correction = 1.0 / length(worldPosition) - 1.0;

                vec3 tileRelativeSurfacePosition = localPosition + worldPosition * correction;
                vec4 position = vec4(tileRelativeSurfacePosition, 1.0) + uOriginOffset;
                position.xyz += sphereElevationOffset(tileRelativeSurfacePosition + uTileOrigin.xyz);


                gl_Position = uFrameUniforms.vpMatrix * position;
                styleIndex = e_styleIndex[0];
        ) + stripedAssignment + OMMShaderCode(
            }
    );
}

std::string ColorPolygonGroup2dShaderOpenGl::getFragmentShader() {
    return isStriped ? OMMVersionedGlesShaderCode(320 es, 300 es,
                        // Striped Shader
                        precision highp float;

                        ) + getPolygonStylesUBODefinition(isStriped) + OMMShaderCode(

                        uniform vec2 scaleFactors;

                        flat in int styleIndex;
                        in vec2 uv;

                        uniform bool uDiscardTransparent;
                        out vec4 fragmentColor;

                        void main() {
                            float totalPx = uPolygonStyles.polygonStyles[styleIndex].stripeWidth + uPolygonStyles.polygonStyles[styleIndex].gapWidth;
                            float adjLineWPx = uPolygonStyles.polygonStyles[styleIndex].stripeWidth / scaleFactors.y * scaleFactors.x;
                            float disPx = (uv.x + uv.y) / scaleFactors.y;

                            float subLevel = clamp(scaleFactors.y / scaleFactors.x - 1.0, 0.0, 1.0);
                            float lineAlpha = 0.0;
                            if (mod(disPx, totalPx) <= adjLineWPx) {
                                lineAlpha = 1.0;
                            } else if (uPolygonStyles.polygonStyles[styleIndex].fadeInPattern > 0.0 &&
                                       mod(disPx + totalPx * 0.5, totalPx) <= adjLineWPx) {
                                lineAlpha = subLevel;
                            }
                            if (lineAlpha <= 0.0) {
                                if (uDiscardTransparent) discard;
                                fragmentColor = vec4(0.0);
                                return;
                            }

                            vec4 color = vec4(uPolygonStyles.polygonStyles[styleIndex].colorR, uPolygonStyles.polygonStyles[styleIndex].colorG,
                                         uPolygonStyles.polygonStyles[styleIndex].colorB, uPolygonStyles.polygonStyles[styleIndex].colorA * uPolygonStyles.polygonStyles[styleIndex].opacity);
                            if (uDiscardTransparent && color.a == 0.0) discard;
                            fragmentColor = color;
                            fragmentColor.a = 1.0;
                            fragmentColor *= color.a * lineAlpha;
                        }
                  ) : OMMVersionedGlesShaderCode(320 es, 300 es,
                        // Default Color Shader
                        precision highp float;

                        ) + getPolygonStylesUBODefinition(isStriped) + OMMShaderCode(

                        flat in int styleIndex;
                        ) + (extruded ? OMMShaderCode(in vec3 extrusionNormal; in vec2 gradientPosition;) : std::string()) + (patterned ? OMMShaderCode(in vec2 patternPosition; uniform sampler2D patternTextureSampler; uniform vec2 uPatternTextureFactor;) : std::string()) + OMMShaderCode(
                        uniform bool uDiscardTransparent;
                        out vec4 fragmentColor;

                        void main() {
                            vec4 color = vec4(uPolygonStyles.polygonStyles[styleIndex].colorR, uPolygonStyles.polygonStyles[styleIndex].colorG,
                                         uPolygonStyles.polygonStyles[styleIndex].colorB, uPolygonStyles.polygonStyles[styleIndex].colorA * uPolygonStyles.polygonStyles[styleIndex].opacity);
                        ) + (patterned ? OMMShaderCode(
                            PolygonStyle s = uPolygonStyles.polygonStyles[styleIndex];
                            if (s.pattern < 0.0) discard;
                            if (s.pattern > 0.0) {
                                vec2 uv = (s.patternRect.xy + fract(patternPosition / s.patternSize) * s.patternRect.zw) * uPatternTextureFactor;
                                color = texture(patternTextureSampler, uv);
                                color.a *= s.opacity;
                            }
                        ) : std::string()) + (extruded ? OMMShaderCode(
                            if (color.a <= 0.0) discard;
                            {
                                vec3 normal = normalize(extrusionNormal);
                                color.rgb *= 0.55 + 0.45 * abs(dot(normal, normalize(vec3(1, 2, 3))));
                                // Match coincident building-part walls at the same height.
                                float wallShade = 1.0 - 0.25 * exp(-max(gradientPosition.x, 0.0) / 20.0);
                                color.rgb *= mix(1.0, mix(wallShade, 1.0, gradientPosition.y), uPolygonStyles.polygonStyles[styleIndex].gradient);
                            }
                        ) : std::string()) + OMMShaderCode(
                            if (uDiscardTransparent && color.a == 0.0) discard;
                            fragmentColor = color;
                            fragmentColor.a = 1.0;
                            fragmentColor *= color.a;
                        });
}
