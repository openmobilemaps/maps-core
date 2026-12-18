/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "ColorLineGroup2dShaderOpenGl.h"
#include "OpenGlContext.h"
#include "OpenGlHelper.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

ColorLineGroup2dShaderOpenGl::ColorLineGroup2dShaderOpenGl(bool projectOntoUnitSphere, bool simple)
        : projectOntoUnitSphere(projectOntoUnitSphere),
          isSimpleLine(simple),
          sizeLineValues(simple ? sizeSimpleLineValues : sizeFullLineValues),
          sizeLineValuesArray((simple ? sizeSimpleLineValues : sizeFullLineValues) * MAX_NUM_STYLES),
          programName(simple ? (projectOntoUnitSphere
                                ? "UBMAP_ColorSimpleLineGroupUnitSphereShaderOpenGl"
                                : "UBMAP_ColorSimpleLineGroupShaderOpenGl") : projectOntoUnitSphere
                                                                              ? "UBMAP_ColorLineGroupUnitSphereShaderOpenGl"
                                                                              : "UBMAP_ColorLineGroupShaderOpenGl") {
    lineValues.resize(sizeLineValuesArray);
}

std::shared_ptr<ShaderProgramInterface> ColorLineGroup2dShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }

std::string ColorLineGroup2dShaderOpenGl::getProgramName() { return programName + (lineProgressEnabled ? "_Metrics" : ""); }

void ColorLineGroup2dShaderOpenGl::setupProgram(const std::shared_ptr<::RenderingContextInterface> &context) {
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

    openGlContext->storeProgram(getProgramName(), program);

    GLuint lineStyleUniformBlockIdx = glGetUniformBlockIndex(program, "LineStyleCollection");
    if (lineStyleUniformBlockIdx == GL_INVALID_INDEX) {
        LogError <<= "Uniform block LineStyleCollection not found";
    }
    glUniformBlockBinding(program, lineStyleUniformBlockIdx, STYLE_UBO_BINDING);
}

void ColorLineGroup2dShaderOpenGl::setupGlObjects(const std::shared_ptr<::OpenGlContext> &context) {
    if (lineStyleBuffer == 0) {
        glGenBuffers(1, &lineStyleBuffer);
        glBindBuffer(GL_UNIFORM_BUFFER, lineStyleBuffer);
        // maximum number of lineStyles and numStyles, padded to 16 byte alignment
        glBufferData(GL_UNIFORM_BUFFER, sizeLineValuesArray * sizeof(GLfloat) + sizeof(GLint) + 3 * sizeof(GLint), nullptr,
                     GL_DYNAMIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }

    int program = context->getProgram(getProgramName());
    trimHandle = glGetUniformLocation(program, "lineTrim");
    gradientEnabledHandle = glGetUniformLocation(program, "gradientEnabled");
    gradientTextureHandle = glGetUniformLocation(program, "gradientTexture");
    dashingScaleFactorHandle = glGetUniformLocation(program, "dashingScaleFactor");
}

void ColorLineGroup2dShaderOpenGl::clearGlObjects() {
    std::lock_guard<std::recursive_mutex> lock(styleMutex);
    if (gradientTexture) glDeleteTextures(1, &gradientTexture);
    gradientTexture = 0;
    gradientUpdated = true;
    gradientEnabledHandle = -1;
    if (lineStyleBuffer > 0) {
        std::lock_guard<std::recursive_mutex> lock(styleMutex);
        glDeleteBuffers(1, &lineStyleBuffer);
        lineStyleBuffer = 0;
        stylesUpdated = true;
    }
    dashingScaleFactorHandle = -1;
}

void ColorLineGroup2dShaderOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);

    glBindBufferBase(GL_UNIFORM_BUFFER, STYLE_UBO_BINDING, lineStyleBuffer);

    {
        std::lock_guard<std::recursive_mutex> lock(styleMutex);
        if (numStyles == 0) {
            return;
        }

        if (dashingScaleFactorHandle >= 0) {
            glUniform1f(dashingScaleFactorHandle, dashingScaleFactor);
        }

        if (lineProgressEnabled) {
            glUniform4fv(trimHandle, 2, trim.data());
            glUniform1i(gradientEnabledHandle, gradientEnabled);
            glUniform1i(gradientTextureHandle, 1);
            glActiveTexture(GL_TEXTURE1);
            if (gradientTexture == 0) {
                glGenTextures(1, &gradientTexture);
                glBindTexture(GL_TEXTURE_2D, gradientTexture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                // Trim-only rendering still needs a complete sampler texture.
                const uint8_t pixel[4] = {};
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            } else {
                glBindTexture(GL_TEXTURE_2D, gradientTexture);
            }
            if (gradientEnabled && gradientUpdated) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, gradient.data());
                gradientUpdated = false;
            }
            glActiveTexture(GL_TEXTURE0);
        }
        if (stylesUpdated) {
            stylesUpdated = false;
            glBindBuffer(GL_UNIFORM_BUFFER, lineStyleBuffer);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, numStyles * sizeLineValues * sizeof(GLfloat), &lineValues[0]);
            glBufferSubData(GL_UNIFORM_BUFFER, MAX_NUM_STYLES * sizeLineValues * sizeof(GLfloat), sizeof(GLint), &numStyles);
            glBindBuffer(GL_UNIFORM_BUFFER, 0);
        }
    }
}

bool ColorLineGroup2dShaderOpenGl::isRenderable() {
    std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
    return numStyles > 0;
}

bool ColorLineGroup2dShaderOpenGl::rendersVerticalLines() {
    std::lock_guard<std::recursive_mutex> lock(styleMutex);
    if (!projectOntoUnitSphere || isSimpleLine) return false;
    // Full LineStyle's vertical flag is float 25 of each std140 element.
    for (int i = 0; i < numStyles; ++i) {
        if (lineValues[i * sizeFullLineValues + 25] >= 0.5f) return true;
    }
    return false;
}

void ColorLineGroup2dShaderOpenGl::setStyles(const ::SharedBytes & styles) {
    assert(styles.elementCount <= MAX_NUM_STYLES);
    assert(styles.elementCount * styles.bytesPerElement <= lineValues.size() * sizeof(float));
    {
        std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
        if(styles.elementCount > 0) {
            std::memcpy(lineValues.data(), (void *)styles.address, styles.elementCount * styles.bytesPerElement);
        }

        numStyles = styles.elementCount;
        stylesUpdated = true;
    }
}

void ColorLineGroup2dShaderOpenGl::setLineTrim(const SharedBytes &properties) {
    if (properties.elementCount != 8 || properties.bytesPerElement != sizeof(float)) throw std::invalid_argument("Invalid line trim payload");
    std::lock_guard<std::recursive_mutex> lock(styleMutex);
    lineProgressEnabled = true;
    std::memcpy(trim.data(), reinterpret_cast<const void *>(properties.address), sizeof(trim));
}

void ColorLineGroup2dShaderOpenGl::setGradient(const SharedBytes &colors) {
    assert(colors.elementCount == 0 || (colors.elementCount == 256 && colors.bytesPerElement == 16));
    std::lock_guard<std::recursive_mutex> lock(styleMutex);
    gradientEnabled = colors.elementCount != 0;
    if (!gradientEnabled) return;
    gradient.resize(256 * 4);
    const auto samples = reinterpret_cast<const float *>(colors.address);
    for (size_t i = 0; i < gradient.size(); ++i) gradient[i] = static_cast<uint8_t>(std::lround(std::clamp(samples[i], 0.0f, 1.0f) * 255.0f));
    gradientUpdated = true;
}

void ColorLineGroup2dShaderOpenGl::setDashingScaleFactor(float factor) {
    {
        std::lock_guard<std::recursive_mutex> overlayLock(styleMutex);
        this->dashingScaleFactor = factor;
    }
}

static const std::string definitionsLineBlur = OMMShaderCode
(
    const float blurRadiusPx = 1.0; // Anti-aliasing blur radius

float lineVerticalFadeAlpha(float signedHeight, float renderedWidth, float styleBlur, float fade) {
    // Undo the AA/blur extension to measure height across the painted ribbon.
    float extent = 1.0 + 2.0 * max(1.0, styleBlur) / max(renderedWidth, 1e-6);
    float height = clamp(0.5 * (signedHeight * extent + 1.0), 0.0, 1.0);
    return mix(1.0, (1.0 - height) * (1.0 - height), fade);
}



    // @param lineSide signed distance from line center
    float lineBlurAlpha(float lineSide, float styleWidth, float styleBlur, float scaleFactor) {
        float scaledWidth = styleWidth * scaleFactor;
        float halfScaledWidth = scaledWidth / 2.0;
        float scaledBlur = max(blurRadiusPx, styleBlur) * scaleFactor;
        float lineEdgeDistance      = halfScaledWidth - abs(lineSide) * (halfScaledWidth + scaledBlur);
        float otherLineEdgeDistance = halfScaledWidth + abs(lineSide) * (halfScaledWidth + scaledBlur);
        return  smoothstep(-scaledBlur, scaledBlur, lineEdgeDistance)
              * smoothstep(-scaledBlur, scaledBlur, otherLineEdgeDistance) // for lines narrower than blur-diameter (halfWidth < halfBlur), take into account fade towards _other_ edge
              * min(1.0, halfScaledWidth / scaledBlur); // scaling for thin lines to preserve overall "energy"
    }

    float lineGapBlurAlpha(float lineSide, float styleWidth, float renderedWidth, float styleBlur, float scaleFactor) {
        float scaledWidth = styleWidth * scaleFactor;
        float halfScaledWidth = scaledWidth / 2.0;
        float scaledBlur = max(blurRadiusPx, styleBlur) * scaleFactor;
        float halfScaledRenderedWidth = renderedWidth * scaleFactor / 2.0;
        float lineDistance = abs(lineSide) * (halfScaledRenderedWidth + scaledBlur);
        float casingDistance = abs(lineDistance - (renderedWidth - styleWidth) * scaleFactor / 2.0);
        if (casingDistance >= halfScaledWidth + scaledBlur) {
            return 0.0;
        }
        float lineEdgeDistance = halfScaledWidth - casingDistance;
        float otherLineEdgeDistance = halfScaledWidth + casingDistance;
        float alpha = smoothstep(-scaledBlur, scaledBlur, lineEdgeDistance)
                    * smoothstep(-scaledBlur, scaledBlur, otherLineEdgeDistance)
                    * min(1.0, halfScaledRenderedWidth / scaledBlur);
        if (halfScaledRenderedWidth < scaledBlur) {
            alpha *= smoothstep(-scaledBlur, scaledBlur, halfScaledRenderedWidth + lineDistance);
        }
        return alpha;
    }
);


std::string ColorLineGroup2dShaderOpenGl::getLineStylesUBODefinition(bool isSimpleLine) {
    if (isSimpleLine) {
        return OMMShaderCode(
                struct SimpleLineStyle {
                    float width; // 0
                    float colorR; // 1
                    float colorG; // 2
                    float colorB; // 3
                    float colorA; // 4
                    float opacity; // 5
                    float capType; // 6
                };

                // Note: we use vec4 instead of SimpleLineStyle for the lineValues in uLineStyles
                // because having structs in uniforms leads to _very_ slow shader compilation in some WebGL implementations (notably Firefox on MacOS, blocking for many seconds).
                layout (std140) uniform LineStyleCollection {
                    vec4 lineValues[2 * ) + std::to_string(MAX_NUM_STYLES) + OMMShaderCode(];
                    lowp int numStyles;
                } uLineStyles;

                SimpleLineStyle getSimpleLineStyle(int index) {
                    return SimpleLineStyle(
                        uLineStyles.lineValues[2*index+0].x,
                        uLineStyles.lineValues[2*index+0].y,
                        uLineStyles.lineValues[2*index+0].z,
                        uLineStyles.lineValues[2*index+0].w,
                        uLineStyles.lineValues[2*index+1].x,
                        uLineStyles.lineValues[2*index+1].y,
                        uLineStyles.lineValues[2*index+1].z
                    );
                }

        );
    } else {
        return OMMShaderCode(
                struct LineStyle {
                    float renderedWidth; // 0
                    float colorR; // 1
                    float colorG; // 2
                    float colorB; // 3
                    float colorA; // 4
                    float gapColorR; // 5
                    float gapColorG; // 6
                    float gapColorB; // 7
                    float gapColorA; // 8
                    float dashWidth; // 9
                    float opacity; // 10
                    float blur; // 11
                    float width; // 12
                    float numDashValues; // 13
                    float dashArray0; // 14
                    float dashArray1; // 15
                    float dashArray2; // 16
                    float dashArray3; // 17
                    float dashFade; // 18
                    float dashAnimationSpeed; // 19
                    float offset; // 20
                    float dotted; // 21
                    float dottedSkew; // 22
                    float progressStart; // 23
                    float progressScale; // 24
                    float vertical; // 25
                    float anchor; // 26
                    float verticalFade; // 27
                };

                // Note: vec4, not struct, see comment above
                layout (std140) uniform LineStyleCollection {
                    vec4 lineValues[7 * ) + std::to_string(MAX_NUM_STYLES) + OMMShaderCode(];
                    lowp int numStyles;
                } uLineStyles;

                LineStyle getLineStyle(int index) {
                    return LineStyle(
                        uLineStyles.lineValues[7*index+0].x,
                        uLineStyles.lineValues[7*index+0].y,
                        uLineStyles.lineValues[7*index+0].z,
                        uLineStyles.lineValues[7*index+0].w,
                        uLineStyles.lineValues[7*index+1].x,
                        uLineStyles.lineValues[7*index+1].y,
                        uLineStyles.lineValues[7*index+1].z,
                        uLineStyles.lineValues[7*index+1].w,
                        uLineStyles.lineValues[7*index+2].x,
                        uLineStyles.lineValues[7*index+2].y,
                        uLineStyles.lineValues[7*index+2].z,
                        uLineStyles.lineValues[7*index+2].w,
                        uLineStyles.lineValues[7*index+3].x,
                        uLineStyles.lineValues[7*index+3].y,
                        uLineStyles.lineValues[7*index+3].z,
                        uLineStyles.lineValues[7*index+3].w,
                        uLineStyles.lineValues[7*index+4].x,
                        uLineStyles.lineValues[7*index+4].y,
                        uLineStyles.lineValues[7*index+4].z,
                        uLineStyles.lineValues[7*index+4].w,
                        uLineStyles.lineValues[7*index+5].x,
                        uLineStyles.lineValues[7*index+5].y,
                        uLineStyles.lineValues[7*index+5].z,
                        uLineStyles.lineValues[7*index+5].w,
                        uLineStyles.lineValues[7*index+6].x,
                        uLineStyles.lineValues[7*index+6].y,
                        uLineStyles.lineValues[7*index+6].z,
                        uLineStyles.lineValues[7*index+6].w
                    );
                }
        );
    }
}

std::string ColorLineGroup2dShaderOpenGl::getVertexShader() {
    bool is3d = projectOntoUnitSphere;
    bool isSimple = isSimpleLine;

    return
        OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
        precision highp float;
        uniform vec4 originOffset;
        ) +

        (is3d ? OMMShaderCode(
            in vec3 position;
            in uvec3 packedExtrude;
            // draped onto the terrain height field, see BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION
            uniform vec4 uLineOrigin;
            uniform bool uTerrainDraped;
            uniform vec2 uViewportSize;
        ) + TERRAIN_FIELD_DEFINITION :
        OMMShaderCode(
            in vec2 position;
            in uvec2 packedExtrude;
        )) +

        OMMShaderCode(
            in float lengthPrefix;
            in float lengthCorrection;
            in float stylingIndex;

            out vec4 outColor;
            flat out int outStylingIndex;
            out float outLineSide;
        )
        + (isSimple ? " " :
        OMMShaderCode(
            out float outLengthPrefix;
            out float outLineProgress;
            out float outVerticalFadeHeight;
        ))

        + std::string("\n#define LINE_PROGRESS ") + (lineProgressEnabled ? "(style.progressStart + lengthPrefix * style.progressScale)\n" : "0.0\n")
        + getLineStylesUBODefinition(isSimple)
        + definitionsLineBlur

        + (is3d ? OMMShaderCode(
            // Keep offsets relative to base for precision at narrow stroke widths.
            vec3 lineTerrainOffset(vec3 base, vec3 extrusion) {
                vec3 displaced = base + extrusion;
                // Compute the relative squared-radius change without subtracting
                // nearly equal lengths. Rationalize 1 / sqrt(1 + change) - 1
                // so sub-meter strokes retain their radial correction in float.
                float change = (2.0 * dot(base, extrusion) + dot(extrusion, extrusion)) / dot(base, base);
                float root = sqrt(1.0 + change);
                float ratio = 1.0 / root;
                float radial = -change / (root * (root + 1.0));
                return extrusion * ratio + base * radial
                    + sphereElevationOffset(displaced);
            }

            // Match constrainLineTerrainWidth in LineTerrainMesh.h and Metal.
            // Sample once and clamp the displaced vector, preserving its direction.
            // Curved terrain may lie above or below the clamped point.
            vec4 constrainedLineTerrainOffset(vec3 base, vec3 offset, vec3 extrusion, vec3 centerElevation) {
                vec3 center = dot(offset, offset) > 0.0 ? lineTerrainOffset(base, offset) : centerElevation;
                float limit = length(extrusion);
                if (!(limit > 0.0)) return vec4(center, 0.0);
                vec3 point = lineTerrainOffset(base, offset + extrusion);
                vec3 delta = point - center;
                float distance = length(delta);
                if (distance <= limit) return vec4(point, 1.0);
                float scale = limit / distance;
                return vec4(center + delta * scale, scale);
            }

            // render system units covered by one screen pixel at the given clip-space position;
            // the focal length is recovered from the y-row of the view-projection matrix
            float lineUnitsPerPixel(vec4 clipPosition, mat4 vpMatrix, vec2 viewportSize) {
                float focal = length(vec3(vpMatrix[0][1], vpMatrix[1][1], vpMatrix[2][1]));
                return 2.0 * abs(clipPosition.w) / max(focal * viewportSize.y, 1e-9);
            }

            const float lineDistanceTaper = 0.5;
            float lineDistanceTaperFactor(float unitsPerPixel, float scalingFactor) {
                return pow(clamp(scalingFactor / unitsPerPixel, 0.0, 1.0), lineDistanceTaper);
            }
        ) : "")

        + OMMShaderCode(
            vec2 unpackLineExtrude(uvec2 bits, uint shift) {
                return vec2(ivec2(bits << shift) >> 16) * (2.0 / 32767.0);
            }
            vec3 unpackLineExtrude(uvec3 bits, uint shift) {
                return vec3(ivec3(bits << shift) >> 16) * (2.0 / 32767.0);
            }
            void main() {
        ) + (is3d ? OMMShaderCode(
                vec3 extrude = unpackLineExtrude(packedExtrude, 16u);
                vec3 offsetExtrude = unpackLineExtrude(packedExtrude, 0u);
        ) : OMMShaderCode(
                vec2 extrude = unpackLineExtrude(packedExtrude, 16u);
                vec2 offsetExtrude = unpackLineExtrude(packedExtrude, 0u);
        )) + OMMShaderCode(
                // stylingIndex packs styleIndex * 100 + side (see LineGeometryBuilder::pushLineVertex).
                float styleGroup = floor(stylingIndex / 100.0 + 0.5);
                float lineSide = stylingIndex - styleGroup * 100.0;
                int index = clamp(int(styleGroup) & 255, 0, uLineStyles.numStyles);
                ) +
                (isSimple ? OMMShaderCode(
                    SimpleLineStyle style = getSimpleLineStyle(index);
                ) : OMMShaderCode(
                    LineStyle style = getLineStyle(index);
                )) + (isSimple ? OMMShaderCode(
                    float width = style.width / 2.0 * uFrameUniforms.frameSpecs.x;
                    float offset = 0.0;
                    float anchor = 0.0;
                    bool vertical = false;
                ) : OMMShaderCode(
                    float width = style.renderedWidth / 2.0 * uFrameUniforms.frameSpecs.x;
                    float offset = style.offset * uFrameUniforms.frameSpecs.x;
                    float anchor = style.anchor;
                    bool vertical = style.vertical >= 0.5;
                )) +
                (isSimple ? OMMShaderCode(
                    float blur = blurRadiusPx * uFrameUniforms.frameSpecs.x;
                ) : OMMShaderCode(
                    float blur = max(blurRadiusPx, style.blur) * uFrameUniforms.frameSpecs.x;
                )) +
                (is3d ? (OMMShaderCode(
                    vec3 elevationOffset = sphereElevationOffset(position + uLineOrigin.xyz);
                    {
                        vec4 clipCenter = uFrameUniforms.vpMatrix * (vec4(position + elevationOffset, 1.0) + originOffset);
                        float unitsPerPixel = lineUnitsPerPixel(clipCenter, uFrameUniforms.vpMatrix, uViewportSize);
                        float pixelWidth = unitsPerPixel * lineDistanceTaperFactor(unitsPerPixel, uFrameUniforms.frameSpecs.x);
                ) + (isSimple ? OMMShaderCode(
                        width = style.width / 2.0 * pixelWidth;
                        blur = blurRadiusPx * pixelWidth;
                ) : OMMShaderCode(
                        width = style.renderedWidth / 2.0 * pixelWidth;
                        offset = style.offset * pixelWidth;
                        blur = max(blurRadiusPx, style.blur) * pixelWidth;
                )) + OMMShaderCode(
                    }
                    vec3 up = normalize(position + uLineOrigin.xyz);
                    vec3 anchorShift = -(vertical ? up : offsetExtrude) * anchor * width;
                    vec4 extendedPosition = vec4(position + offsetExtrude * offset + extrude * (width + blur) + anchorShift, 1.0) + originOffset;
                    float extrusionScale = 1.0;
                    if (vertical) {
                        // Drape the centerline once, then extrude along local up.
                        vec3 center = dot(offsetExtrude * offset, offsetExtrude * offset) > 0.0
                            ? lineTerrainOffset(position + uLineOrigin.xyz, offsetExtrude * offset) : elevationOffset;
                        extendedPosition.xyz = position + originOffset.xyz + center + extrude * (width + blur) + anchorShift;
                    } else if (uTerrainDisplacement.x >= 0.5) {
                        vec4 displaced = constrainedLineTerrainOffset(position + uLineOrigin.xyz, offsetExtrude * offset + anchorShift,
                            extrude * (width + blur), elevationOffset);
                        extendedPosition.xyz = position + originOffset.xyz + displaced.xyz;
                        extrusionScale = displaced.w;
                    }
                )) :
                OMMShaderCode(
                    vec4 extendedPosition = vec4(position + offsetExtrude * (offset - anchor * width) + extrude * (width + blur), 0.0, 1.0) + originOffset;
                    float extrusionScale = 1.0;
                )) +

                (isSimple ? " " :
                OMMShaderCode(
                    outLengthPrefix = lengthPrefix + lengthCorrection * width * extrusionScale;
                    outLineProgress = LINE_PROGRESS;
                ) + (is3d ? OMMShaderCode(
                    // Round caps use lineSide for radial coverage, not signed height.
                    outVerticalFadeHeight = vertical ? dot(extrude, up) : 0.0;
                ) : OMMShaderCode(
                    outVerticalFadeHeight = 0.0;
                ))) +

                OMMShaderCode(
                    outLineSide = lineSide;
                    outStylingIndex = index;
                    outColor = vec4(style.colorR,
                                    style.colorG,
                                    style.colorB,
                                    style.colorA);

                    gl_Position = uFrameUniforms.vpMatrix * extendedPosition;
                }
        );
}

std::string ColorLineGroup2dShaderOpenGl::getSimpleLineFragmentShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
           precision highp float;
           )

           + std::string("const bool hasLineProgress = ") + (lineProgressEnabled ? "true;" : "false;")
           + getLineStylesUBODefinition(isSimpleLine)
           + definitionsLineBlur

           + OMMShaderCode(
           uniform bool uIsPassMasked;

           in vec4 outColor;
           in float outLineSide;
           flat in int outStylingIndex;
           out vec4 fragmentColor;

           void main() {
               SimpleLineStyle style = getSimpleLineStyle(outStylingIndex);
               float coverage = lineBlurAlpha(outLineSide, style.width, 0.0, uFrameUniforms.frameSpecs.x);
               if (uIsPassMasked ? coverage < 1.0 : coverage == 0.0) {
                   discard;
               }
               float a = outColor.a * style.opacity * coverage;
               fragmentColor = vec4(outColor.rgb, 1.0) * a;
           });
}

std::string ColorLineGroup2dShaderOpenGl::getLineFragmentShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                      precision highp float;
           )

           + std::string("const bool hasLineProgress = ") + (lineProgressEnabled ? "true;" : "false;")
           + getLineStylesUBODefinition(isSimpleLine)
           + definitionsLineBlur

           + OMMShaderCode(
                   uniform vec4 lineTrim[2];
                   uniform int gradientEnabled;
                   uniform sampler2D gradientTexture;
                   uniform float dashingScaleFactor;
                   uniform bool uIsPassMasked;

                   in vec4 outColor;
                   in float outLengthPrefix;
                   in float outLineProgress;
                   in float outLineSide;
                   in float outVerticalFadeHeight;
                   flat in int outStylingIndex;
                   out vec4 fragmentColor;

                   void main() {
                       LineStyle style = getLineStyle(outStylingIndex);
                       float opacity = style.opacity;

                       if(opacity == 0.0) {
                           discard;
                       }

                       float blurAlpha = style.renderedWidth > style.width
                               ? lineGapBlurAlpha(outLineSide, style.width, style.renderedWidth, style.blur, uFrameUniforms.frameSpecs.x)
                               : lineBlurAlpha(outLineSide, style.width, style.blur, uFrameUniforms.frameSpecs.x);
                       if (style.vertical >= 0.5 && style.verticalFade > 0.0) {
                           blurAlpha *= lineVerticalFadeAlpha(outVerticalFadeHeight, style.renderedWidth, style.blur, style.verticalFade);
                       }
                       if (uIsPassMasked ? blurAlpha < 1.0 : blurAlpha == 0.0) {
                           discard;
                       }
                       float a = outColor.a * opacity * blurAlpha;
                       vec4 mainColor = vec4(outColor.rgb, 1.0) * a;
                       if (hasLineProgress && gradientEnabled != 0) {
                           float u = (clamp(outLineProgress, 0.0, 1.0) * 255.0 + 0.5) / 256.0;
                           mainColor = texture(gradientTexture, vec2(u, 0.5)) * opacity * blurAlpha;
                       }

                       if (hasLineProgress) {
                           vec4 t = lineTrim[0];
                           if (t.y > t.x && outLineProgress >= t.x && outLineProgress <= t.y) {
                               float factor = 1.0;
                               if (t.z > 0.0) factor = min(factor, clamp((outLineProgress - t.x) / t.z, 0.0, 1.0));
                               if (t.w > 0.0) factor = min(factor, clamp((t.y - outLineProgress) / t.w, 0.0, 1.0));
                               mainColor = mix(mainColor, lineTrim[1] * opacity * blurAlpha, factor);
                           }
                           if (mainColor.a == 0.0) discard;
                       }

                       if ((style.dotted == 1.0 || style.numDashValues > 0.0) && (style.dashWidth <= 0.0 || style.width <= 0.0)) {
                           discard;
                       }

                       if (style.dotted == 1.0) {
                           float skew = style.dottedSkew;

                           float scaledWidth = style.dashWidth * dashingScaleFactor;
                           float cycleLength = scaledWidth * skew;
                           float timeOffset = uFrameUniforms.frameSpecs.y * style.dashAnimationSpeed * scaledWidth;
                           float skewOffset = (1.0 - skew) * style.dashWidth * dashingScaleFactor * 0.5;
                           float positionInCycle = mod(outLengthPrefix + timeOffset + skewOffset, 2.0 * cycleLength) / cycleLength * skew;

                           float scalingRatio = scaledWidth / (style.width * uFrameUniforms.frameSpecs.x);
                           vec2 pos = vec2((positionInCycle * 2.0 - 1.0) * scalingRatio, outLineSide);

                           if(dot(pos, pos) >= 1.0) {
                               discard;
                           }
                       } else if(style.numDashValues > 0.0) {
                           float aGap = style.gapColorA * opacity * blurAlpha;
                           vec4 gapColor = vec4(style.gapColorR, style.gapColorG, style.gapColorB, 1.0) * aGap;

                           float scaledWidth = style.dashWidth * dashingScaleFactor;
                           float timeOffset = uFrameUniforms.frameSpecs.y * style.dashAnimationSpeed * scaledWidth;
                           float intraDashPos = mod(outLengthPrefix + timeOffset, style.dashArray3 * scaledWidth);

                           float dxt = style.dashArray0 * scaledWidth;
                           float dyt = style.dashArray1 * scaledWidth;
                           float dzt = style.dashArray2 * scaledWidth;
                           float dwt = style.dashArray3 * scaledWidth;

                           if (style.dashFade == 0.0) {
                               if ((intraDashPos > dxt && intraDashPos < dyt) || (intraDashPos > dzt && intraDashPos < dwt)) {
                                   // Simple case without fade
                                   fragmentColor = gapColor;
                                   return;
                               } else {
                                   fragmentColor = mainColor;
                                   return;
                               }
                           } else {
                               if (intraDashPos > dxt && intraDashPos < dyt) {
                                   float relG = (intraDashPos - dxt) / (dyt - dxt);

                                   if(relG < (style.dashFade * 0.5)) {
                                       float wg = relG / (style.dashFade * 0.5);
                                       fragmentColor = gapColor * wg + mainColor * (1.0 - wg);
                                       return;
                                   } else {
                                       fragmentColor = gapColor;
                                       return;
                                   }
                               }

                               if (intraDashPos > dzt && intraDashPos < dwt) {
                                   float relG = (intraDashPos - dzt) / (dwt - dzt);
                                   if (relG < style.dashFade) {
                                       float wg = relG / style.dashFade;
                                       fragmentColor = gapColor * wg + mainColor * (1.0 - wg);
                                       return;
                                   } else if (1.0 - relG < style.dashFade) {
                                       float wg = (1.0 - relG) / style.dashFade;
                                       fragmentColor = gapColor * wg + mainColor * (1.0 - wg);
                                       return;
                                   }
                                   else {
                                       fragmentColor = gapColor;
                                       return;
                                   }
                               }
                           }
                       }

                       if(mainColor.a == 0.0) {
                           discard;
                       }

                       fragmentColor = mainColor;
                   });
}

std::string ColorLineGroup2dShaderOpenGl::getFragmentShader() {
    if (isSimpleLine) {
        return getSimpleLineFragmentShader();
    } else {
        return getLineFragmentShader();
    }
}
