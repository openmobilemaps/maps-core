/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BaseShaderProgramOpenGl.h"
#include <cmath>
#include <vector>

int BaseShaderProgramOpenGl::loadShader(int type, std::string shaderCode, float clipPositionScale, bool writeFragmentDepth) {
    if (type == GL_FRAGMENT_SHADER && writeFragmentDepth) {
        const auto mainPosition = shaderCode.find("void main");
        const auto mainBrace = mainPosition == std::string::npos ? std::string::npos : shaderCode.find('{', mainPosition);
        if (mainPosition != std::string::npos && mainBrace != std::string::npos) {
            const std::string logarithmicDepthDefinition =
                "\nconst highp float ommClipPositionScale = " + std::to_string(clipPositionScale) + R"(;
uniform highp vec3 uLogDepthParams;
uniform highp float uDrapedDepthToleranceMeters;

highp float ommFragmentDepth() {
    if (uLogDepthParams.x < 0.5) {
        return gl_FragCoord.z;
    }
    const highp float earthRadiusMeters = 6378137.0;
    highp float nearDistance = exp2(uLogDepthParams.y);
    // Compensate for scaling gl_Position when recovering camera depth from 1/w.
    highp float cameraDepth = max(1.0 / (gl_FragCoord.w * ommClipPositionScale), nearDistance);
    // The log mapping is monotonic: relaxing the incoming camera distance implements
    // a per-fragment tolerance while the regular LEQUAL test still rejects real occlusion.
    highp float cameraDistanceTolerance = max(uDrapedDepthToleranceMeters, 0.0) / earthRadiusMeters;
    cameraDepth = max(cameraDepth - cameraDistanceTolerance, nearDistance);
    return clamp((log2(cameraDepth) - uLogDepthParams.y) * uLogDepthParams.z, 0.0, 1.0);
}

)";
            shaderCode.insert(mainPosition, logarithmicDepthDefinition);
            const auto adjustedMainBrace = mainBrace + logarithmicDepthDefinition.size();
            shaderCode.insert(adjustedMainBrace + 1, "\n    gl_FragDepth = ommFragmentDepth();");
        }
    }

    // create a vertex shader type (GL_VERTEX_SHADER)
    // or a fragment shader type (GL_FRAGMENT_SHADER)
    // or a compute shader type (GL_COMPUTE_SHADER)
    int shader = glCreateShader(type);

    // add the source code to the shader and compile it
    const char *code = shaderCode.c_str();
    int code_length = int(shaderCode.size());
    glShaderSource(shader, 1, &code, &code_length);
    glCompileShader(shader);

    GLint isCompiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &isCompiled);
    if (isCompiled == GL_FALSE) {
        GLint maxLength = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &maxLength);

        // The maxLength includes the NULL character
        std::vector<GLchar> errorLog(maxLength);
        glGetShaderInfoLog(shader, maxLength, &maxLength, &errorLog[0]);

        std::stringstream errorSS;
        errorSS << "Shader " << shader << " failed:\n";

        for (auto a : errorLog) {
            errorSS << a;
        }

        LogError << errorSS.str() <<= ".";
    }
    return shader;
}

bool BaseShaderProgramOpenGl::checkGlProgramLinking(GLuint program) {
    GLint isLinked = 0;

    glGetProgramiv(program, GL_LINK_STATUS, &isLinked);
    if (isLinked == GL_FALSE) {
        GLint maxLength = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &maxLength);

        // The maxLength includes the NULL character
        std::vector<GLchar> infoLog(maxLength);
        glGetProgramInfoLog(program, maxLength, &maxLength, infoLog.data());

        std::stringstream errorSS;
        errorSS << "OpenGL Program Linking failed:\n";

        for (auto a : infoLog) {
            errorSS << a;
        }

        LogError << errorSS.str() <<= ".";
    }
    return isLinked == GL_TRUE;
}

/*
 * Returns the uniform block definition for the frame-wide render values.
 * Caution! The binding location is fixed to BaseShaderProgramOpenGl::FRAME_UBO_BINDING_POINT. To use this buffer and
 * to avoid collisions with other UBOs, other shaders must comply.
 *
 * (Padded to 16 bytes due to std140!)
 */
const std::string BaseShaderProgramOpenGl::FRAME_UBO_DEFINITION =
        OMMShaderCode(layout(std140) uniform FrameUniforms
        {
            highp mat4 vpMatrix;
            highp vec4 origin;
            highp vec2 frameSpecs; // x: screenPixelAsRealMeterFactor, y: timeFrameDeltaSeconds
        } uFrameUniforms;
);

// keep in sync with terrainFieldHeight in DataStructures.metal
const std::string BaseShaderProgramOpenGl::TERRAIN_FIELD_DEFINITION =
        OMMShaderCode(
            uniform highp vec4 uTerrainFieldWindows[12];
            uniform int uTerrainFieldLevelCount;
            uniform highp float uTerrainFieldBlendBand;
            uniform highp sampler2D uTerrainField0;
            uniform highp sampler2D uTerrainField1;
            uniform highp sampler2D uTerrainField2;
            uniform highp sampler2D uTerrainField3;
            uniform highp sampler2D uTerrainField4;
            uniform highp sampler2D uTerrainField5;
            uniform highp sampler2D uTerrainField6;
            uniform highp sampler2D uTerrainField7;
            uniform highp sampler2D uTerrainField8;
            uniform highp sampler2D uTerrainField9;
            uniform highp sampler2D uTerrainField10;
            uniform highp sampler2D uTerrainField11;
            // x: 1 when the object follows the field, y: height offset subtracted from the field
            uniform highp vec2 uTerrainDisplacement;

            // A render system coordinate relative to the north-west corner of window 0, x wrapped into
            // the window's 2-pi period. Absolute render coordinates in float resolve only about 0.4 m;
            // tessellated vertices convert their patch corners first (exact, as the corners lie close
            // to the window) and interpolate the relative values, so the height lookup stays exact
            // between the corners.
            highp vec2 terrainFieldRelative(highp vec2 renderCoord) {
                highp vec4 window = uTerrainFieldWindows[0];
                highp float centerX = window.x + 0.5 * window.z;
                const highp float twoPi = 6.283185307179586;
                highp float x = renderCoord.x - floor((renderCoord.x - centerX) / twoPi + 0.5) * twoPi;
                return vec2(x - window.x, renderCoord.y - window.y);
            }

            // window uv of a coordinate relative to window 0 (terrainFieldRelative)
            highp vec2 terrainFieldUv(highp vec2 relative, int level) {
                highp vec4 window = uTerrainFieldWindows[level];
                return (relative + (uTerrainFieldWindows[0].xy - window.xy)) / window.zw;
            }
        ) +
#ifdef __ANDROID__
        OMMShaderCode(
            highp vec2 terrainFieldSample(highp sampler2D field, highp vec2 uv) {
                // Gather unfiltered texels to avoid precision loss in hardware interpolation (e.g. SM N970F)
                highp vec2 size = vec2(textureSize(field, 0));
                highp vec2 position = clamp(uv * size - 0.5, vec2(0.0), size - 1.0);
                highp vec2 corner = min(floor(position), max(size - 2.0, vec2(0.0)));
                highp vec2 weight = position - corner;

                highp vec2 gatherUv = (corner + 1.0) / size;
                highp vec4 heights = textureGather(field, gatherUv, 0);
                highp vec4 coverage = textureGather(field, gatherUv, 1);

                // Gather returns ul, ur, lr, ll
                highp vec2 lower = mix(vec2(heights.w, coverage.w), vec2(heights.z, coverage.z), weight.x);
                highp vec2 upper = mix(vec2(heights.x, coverage.x), vec2(heights.y, coverage.y), weight.x);
                return mix(lower, upper, weight.y);
            }
        ) +
#else
        OMMShaderCode(
            highp vec2 terrainFieldSample(highp sampler2D field, highp vec2 uv) {
                return texture(field, uv).rg;
            }
        ) +
#endif
        OMMShaderCode(
            // sampler arrays may only be indexed by constants in GLSL ES, hence the switch
            highp vec2 terrainFieldSampleLevel(int level, highp vec2 levelUv) {
                highp vec2 uv = clamp(levelUv, 0.0, 1.0);
                // The blit maps north to the target's top row; OpenGL samples that row at v = 1.
                uv.y = 1.0 - uv.y;
                switch (level) {
                    case 0: return terrainFieldSample(uTerrainField0, uv);
                    case 1: return terrainFieldSample(uTerrainField1, uv);
                    case 2: return terrainFieldSample(uTerrainField2, uv);
                    case 3: return terrainFieldSample(uTerrainField3, uv);
                    case 4: return terrainFieldSample(uTerrainField4, uv);
                    case 5: return terrainFieldSample(uTerrainField5, uv);
                    case 6: return terrainFieldSample(uTerrainField6, uv);
                    case 7: return terrainFieldSample(uTerrainField7, uv);
                    case 8: return terrainFieldSample(uTerrainField8, uv);
                    case 9: return terrainFieldSample(uTerrainField9, uv);
                    case 10: return terrainFieldSample(uTerrainField10, uv);
                    default: return terrainFieldSample(uTerrainField11, uv);
                }
            }

            // the finest level containing the position, blended into the next coarser one towards
            // the window edge so neighbouring vertices never jump between levels
            highp float terrainFieldHeightRelative(highp vec2 relative) {
                int count = min(uTerrainFieldLevelCount, 12);
                for (int l = 0; l < count; ++l) {
                    highp vec2 uv = terrainFieldUv(relative, l);
                    highp float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
                    if (edge < 0.0) {
                        continue;
                    }
                    highp vec2 heightCoverage = terrainFieldSampleLevel(l, uv);
                    // Unfilled or partly filtered DEM coverage must fall back to a coarser level.
                    if (heightCoverage.y < 0.999) {
                        continue;
                    }
                    if (l + 1 < count && edge < uTerrainFieldBlendBand) {
                        highp vec2 nextUv = terrainFieldUv(relative, l + 1);
                        highp float nextEdge = min(min(nextUv.x, 1.0 - nextUv.x), min(nextUv.y, 1.0 - nextUv.y));
                        highp vec2 nextHeightCoverage = terrainFieldSampleLevel(l + 1, nextUv);
                        if (nextEdge >= 0.0 && nextHeightCoverage.y >= 0.999) {
                            return mix(nextHeightCoverage.x, heightCoverage.x, edge / uTerrainFieldBlendBand);
                        }
                    }
                    return heightCoverage.x;
                }
                return 0.0;
            }

            highp float terrainFieldHeight(highp vec2 renderCoord) {
                return terrainFieldHeightRelative(terrainFieldRelative(renderCoord));
            }

            highp float terrainPreciseAtan(highp float y, highp float x) {
                highp float ax = abs(x);
                highp float ay = abs(y);
                highp float mn = min(ax, ay);
                highp float mx = max(ax, ay);

                bool big = mn > 0.41421356 * mx;
                highp float num = big ? mn - mx : mn;
                highp float den = big ? mn + mx : mx;
                highp float a = den > 0.0 ? num / den : 0.0;

                highp float t = a * a;
                highp float p = ((0.0805374449538 * t - 0.138776856032) * t
                                 + 0.199777106478) * t - 0.333329491539;
                highp float r = (big ? 0.78539816339 : 0.0) + (a + a * t * p);
                r = ay > ax ? 1.57079632679 - r : r;
                r = x < 0.0 ? 3.14159265359 - r : r;
                return y < 0.0 ? -r : r;
            }

            // render system coordinate of a unit sphere direction
            highp vec2 renderCoordinateForSphereNormal(highp vec3 surfaceNormal) {
                highp float longitude = terrainPreciseAtan(surfaceNormal.z, -surfaceNormal.x);
                highp float colatitude = terrainPreciseAtan(length(surfaceNormal.xz), surfaceNormal.y);
                return vec2(longitude, -colatitude);
            }

            // height at a render system coordinate: 0 unless the object is displaced
            highp float drapedElevation(highp vec2 renderCoord) {
                if (uTerrainDisplacement.x < 0.5) {
                    return 0.0;
                }
                return terrainFieldHeight(renderCoord) - uTerrainDisplacement.y;
            }

            // drapedElevation at a coordinate relative to window 0 (terrainFieldRelative)
            highp float drapedElevationRelative(highp vec2 relative) {
                if (uTerrainDisplacement.x < 0.5) {
                    return 0.0;
                }
                return terrainFieldHeightRelative(relative) - uTerrainDisplacement.y;
            }

            // elevation offset along the surface normal for an absolute unit sphere position
            highp vec3 sphereElevationOffset(highp vec3 absPosition) {
                if (uTerrainDisplacement.x < 0.5) {
                    return vec3(0.0);
                }
                highp vec3 surfaceNormal = normalize(absPosition);
                return surfaceNormal * (terrainFieldHeight(renderCoordinateForSphereNormal(surfaceNormal)) - uTerrainDisplacement.y);
            }
        );

const std::string BaseShaderProgramOpenGl::MERCATOR_INTERPOLATION_DEFINITION =
        OMMShaderCode(
            const highp float MercatorSeriesMaxSpan = 0.01;
            const highp float MercatorSeriesMaxRelSpan = 0.05;
            // Terrain field coordinates: patches below 0.003 in Mercator y (finer than z11 Web Mercator tiles,
            // 2 pi / 2048 = 0.00307) use the series; coarser patches use the absolute round trip.
            const highp float MercatorSeriesMaxPatchDy = 0.003;

            highp float mercatorY(highp float theta) {
                return log(tan((theta + 3.141592653589793) * 0.5));
            }

            highp vec4 mercatorY(highp vec4 theta) {
                return log(tan((theta + 3.141592653589793) * 0.5));
            }

            highp float mercatorTheta(highp float y) {
                return 2.0 * atan(exp(y)) - 3.141592653589793;
            }

            highp vec4 mercatorBilerpWeights(highp vec2 uv) {
                return vec4((1.0 - uv.x) * (1.0 - uv.y), uv.x * (1.0 - uv.y), (1.0 - uv.x) * uv.y, uv.x * uv.y);
            }

            // keep in sync with mercatorSeriesCoversPatch/mercatorInterpolationOffset in TessellatedShader.metal
            // Offset of theta interpolated in Mercator space from the linear interpolation dot(theta, weights),
            // as a series in the corner deviations; m1 is the rounding error of the float linear interpolation
            // (~0 analytically). Only valid for small spans, see mercatorSeriesCoversPatch.
            highp float mercatorInterpolationOffset(highp vec4 theta, highp vec4 weights, out highp float m1) {
                highp float linear = dot(theta, weights);
                highp vec4 d = theta - linear;
                highp float sinS = -sin(linear);
                highp float cosS = -cos(linear);
                highp float invSin = 1.0 / sinS;
                highp vec4 d2 = d * d;
                m1 = dot(d, weights);
                highp float m2 = dot(d2, weights);
                highp float m3 = dot(d2 * d, weights);

                highp float curvature = invSin * (-0.5 * cosS * m2 + (1.0 + cosS * cosS) * (1.0 / 6.0) * invSin * m3);
                highp float u = m1 + curvature;
                return curvature + 0.5 * cosS * invSin * u * u;
            }

            // Whether the series of mercatorInterpolationOffset is used for a whole patch: its corners span
            // less than MercatorSeriesMaxPatchDy in Mercator y (estimated as the theta extent divided by
            // |sin theta|). Patch constant, so no patch mixes the series with the absolute round trip.
            bool mercatorSeriesCoversPatch(highp vec4 theta) {
                highp vec3 extent = abs(theta.yzw - theta.x);
                return max(max(extent.x, extent.y), extent.z) < MercatorSeriesMaxPatchDy * abs(sin(theta.x));
            }

            highp float mercatorInterpolatedTheta(highp vec4 theta, highp vec4 weights) {
                highp float linear = dot(theta, weights);
                highp vec4 ad = abs(theta - linear);
                highp float span = max(max(ad.x, ad.y), max(ad.z, ad.w));
                if (span > min(MercatorSeriesMaxSpan, MercatorSeriesMaxRelSpan * abs(sin(linear)))) {
                    return mercatorTheta(dot(mercatorY(theta), weights));
                }
                highp float m1;
                highp float offset = mercatorInterpolationOffset(theta, weights, m1);
                return linear + (m1 + offset);
            }
        );

// keep in sync with terrainPatchMercatorRelativeY/quadPatchFieldCoordinate/trianglePatchFieldCoordinate in TessellatedShader.metal
const std::string BaseShaderProgramOpenGl::TERRAIN_PATCH_FIELD_COORDINATE_DEFINITION =
        OMMShaderCode(
            // Terrain field coordinate (relative to window 0, see terrainFieldRelative) of a point in a
            // patch. Absolute render coordinates in float resolve only about 0.4 m, so heights looked
            // up at interpolated absolute coordinates jitter between neighbouring vertices and steep
            // close-up terrain turns wavy. The corners are converted exactly and interpolated in float;
            // patches sharing an edge get identical values on it. For Web Mercator tiles the series
            // offset of mercatorInterpolationOffset is added, beyond its range the absolute round trip.
            highp float terrainPatchMercatorRelativeY(highp float relativeY, highp vec4 theta, highp vec4 weights) {
                if (mercatorSeriesCoversPatch(theta)) {
                    highp float m1;
                    return relativeY + mercatorInterpolationOffset(theta, weights, m1);
                }
                return mercatorTheta(dot(mercatorY(theta), weights)) - uTerrainFieldWindows[0].y;
            }

            highp vec2 quadPatchFieldCoordinate(highp vec2 f00, highp vec2 f01, highp vec2 f10, highp vec2 f11,
                                                highp vec2 uv, bool webMercator) {
                highp vec2 relative = mix(mix(terrainFieldRelative(f00), terrainFieldRelative(f01), uv.x),
                                          mix(terrainFieldRelative(f10), terrainFieldRelative(f11), uv.x), uv.y);
                if (webMercator) {
                    relative.y = terrainPatchMercatorRelativeY(relative.y, vec4(f00.y, f01.y, f10.y, f11.y),
                                                               mercatorBilerpWeights(uv));
                }
                return relative;
            }

            highp vec2 trianglePatchFieldCoordinate(highp vec2 f0, highp vec2 f1, highp vec2 f2, highp vec3 bary,
                                                    bool webMercator) {
                highp vec2 relative = terrainFieldRelative(f0) * bary.x + terrainFieldRelative(f1) * bary.y
                                      + terrainFieldRelative(f2) * bary.z;
                if (webMercator) {
                    relative.y = terrainPatchMercatorRelativeY(relative.y, vec4(f0.y, f1.y, f2.y, f0.y), vec4(bary, 0.0));
                }
                return relative;
            }
        );

void BaseShaderProgramOpenGl::setupFrameUniforms(GLuint frameUniformsBuffer, GLuint identityFrameUniformsBuffer, int64_t vpMatrix,
                                                 const Vec3D &origin, double screenPixelAsRealMeterFactor,
                                                 double timeFrameDeltaSeconds) {
    glBindBuffer(GL_UNIFORM_BUFFER, frameUniformsBuffer);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, 4 * 4 * sizeof(GLfloat), (GLfloat *)vpMatrix);
    std::array<GLfloat, 6> temp{
        (GLfloat) origin.x,
        (GLfloat) origin.y,
        (GLfloat) origin.z,
        1.0f,
        (GLfloat) screenPixelAsRealMeterFactor,
        (GLfloat) timeFrameDeltaSeconds,
    };
    glBufferSubData(GL_UNIFORM_BUFFER, 4 * 4 * sizeof(GLfloat), 6 * sizeof(GLfloat), &temp[0]);
    glBindBuffer(GL_UNIFORM_BUFFER, identityFrameUniformsBuffer);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, 4 * 4 * sizeof(GLfloat), (GLfloat *)IDENTITY_MATRIX);
    glBufferSubData(GL_UNIFORM_BUFFER, 4 * 4 * sizeof(GLfloat), 6 * sizeof(GLfloat), &temp[0]);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
}

void BaseShaderProgramOpenGl::setupGlObjects(const std::shared_ptr<::OpenGlContext> &context) {
    // not used currently
}

void BaseShaderProgramOpenGl::clearGlObjects() {
    baseUniformsProgramMap.clear();
    program = GL_INVALID_INDEX;
}

std::string BaseShaderProgramOpenGl::getVertexShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
                                      uniform mat4 umMatrix;
                                      uniform vec4 uOriginOffset;
                                      in vec4 vPosition;
                                      in vec2 texCoordinate;
                                      out vec2 v_texcoord;

                                      void main() {
                                          mat4 modelToWorldCameraCentric = umMatrix;
                                          modelToWorldCameraCentric[3] += uOriginOffset;
                                          gl_Position = uFrameUniforms.vpMatrix * (modelToWorldCameraCentric * vPosition);
                                          v_texcoord = texCoordinate;
                                      }
    );
}

std::string BaseShaderProgramOpenGl::getFragmentShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
                                      precision mediump float;
                                      uniform sampler2D textureSampler;
                                      in vec2 v_texcoord;
                                      out vec4 fragmentColor;

                                      void main() {
                                          fragmentColor = texture(textureSampler, v_texcoord);
                                      }
    );
}

void BaseShaderProgramOpenGl::setBlendMode(BlendMode blendMode) {
    this->blendMode = blendMode;
}

void BaseShaderProgramOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    auto openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    if (openGlContext) {
        const auto currentProgram = program == GL_INVALID_INDEX || program == 0 ||
                                    programGeneration != openGlContext->getProgramGeneration()
            ? openGlContext->getProgram(getProgramName()) : program;
        preRender(context, isScreenSpaceCoords, currentProgram);
        program = currentProgram;
    }
}

void BaseShaderProgramOpenGl::preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords,
                                      GLuint program) {
    OpenGlContext *openGlContext = static_cast<OpenGlContext *>(context.get());
    if (!openGlContext || program == 0) {
        return;
    }

    glEnable(GL_BLEND);
    switch (blendMode) {
        case BlendMode::NORMAL: {
            openGlContext->setBlendEquation(GL_FUNC_ADD);
            openGlContext->setBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
        }
        case BlendMode::MULTIPLY: {
            openGlContext->setBlendEquation(GL_FUNC_ADD);
            openGlContext->setBlendFuncSeparate(GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA,
                                                GL_ONE_MINUS_CONSTANT_ALPHA);
            break;
        }
        case BlendMode::SCREEN: {
            openGlContext->setBlendEquation(GL_FUNC_ADD);
            openGlContext->setBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR);
            break;
        }
        case BlendMode::DARKEN: {
            // GL_MIN/GL_MAX ignore the blend factors entirely; only the equation matters.
            openGlContext->setBlendEquation(GL_MIN);
            openGlContext->setBlendFunc(GL_ONE, GL_ONE);
            break;
        }
        case BlendMode::LIGHTEN: {
            openGlContext->setBlendEquation(GL_MAX);
            openGlContext->setBlendFunc(GL_ONE, GL_ONE);
            break;
        }
    }

    const auto currentGeneration = openGlContext->getProgramGeneration();
    if (programGeneration != currentGeneration) {
        BaseShaderProgramOpenGl::clearGlObjects();
        programGeneration = currentGeneration;
    }
    auto [entry, inserted] = baseUniformsProgramMap.try_emplace(program);
    auto &uniforms = entry->second;
    if (inserted) {
        uniforms.frameUniformsBufferBlockIdx = glGetUniformBlockIndex(program, "FrameUniforms");
        if (uniforms.frameUniformsBufferBlockIdx == GL_INVALID_INDEX) {
#ifdef DEBUG
            LogInfo << "Uniform block FrameUniforms not found in shader " << getProgramName() << " (program " << program <<= ") - update shader to use the frame-wide uniform values.";
#endif
        } else {
            glUniformBlockBinding(program, uniforms.frameUniformsBufferBlockIdx, FRAME_UBO_BINDING_POINT);
        }
        uniforms.logarithmicDepthUniform = glGetUniformLocation(program, "uLogDepthParams");
        uniforms.drapedDepthToleranceUniform = glGetUniformLocation(program, "uDrapedDepthToleranceMeters");
    }

    if (uniforms.frameUniformsBufferBlockIdx != GL_INVALID_INDEX) {
        glBindBufferBase(GL_UNIFORM_BUFFER, FRAME_UBO_BINDING_POINT, openGlContext->getFrameUniformsBuffer(isScreenSpaceCoords));
    }

    if (uniforms.logarithmicDepthUniform >= 0) {
        const auto &settings = openGlContext->getLogarithmicDepthSettings();
        if (!isScreenSpaceCoords && settings.enabled && settings.nearDistance > 0.0 && settings.farDistance > settings.nearDistance) {
            const float logNear = std::log2(static_cast<float>(settings.nearDistance));
            const float inverseLogRange = 1.0f / std::log2(static_cast<float>(settings.farDistance / settings.nearDistance));
            glUniform3f(uniforms.logarithmicDepthUniform, 1.0f, logNear, inverseLogRange);
        } else {
            glUniform3f(uniforms.logarithmicDepthUniform, 0.0f, 0.0f, 1.0f);
        }
    }
    if (uniforms.drapedDepthToleranceUniform >= 0) {
        glUniform1f(uniforms.drapedDepthToleranceUniform, drapedDepthToleranceMeters);
    }
}
