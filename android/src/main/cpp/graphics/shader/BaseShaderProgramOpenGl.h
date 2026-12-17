/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#ifdef __EMSCRIPTEN__
#define OOM_VERSION(version, versionWasm) #versionWasm
#else
#define OOM_VERSION(version, versionWasm) #version
#endif

#define OMMShaderCode(...) std::string(#__VA_ARGS__)

#define OMMVersionedGlesShaderCode(version, versionWasm, ...) std::string("#version " OOM_VERSION(version, versionWasm) "\n" #__VA_ARGS__)
#define OMMVersionedGlesShaderCodeWithFrameUBO(version, versionWasm, ...) std::string("#version " OOM_VERSION(version, versionWasm) "\n") + FRAME_UBO_DEFINITION + ("\n" #__VA_ARGS__)

#include "Logger.h"
#include "ShaderProgramInterface.h"
#include "opengl_wrapper.h"
#include "BlendMode.h"
#include "OpenGlContext.h"
#include <unordered_map>

class BaseShaderProgramOpenGl: public ShaderProgramInterface {
public:
    static int loadShader(int type, std::string shaderCode, float clipPositionScale = 1.0f, bool writeFragmentDepth = true);

    static bool checkGlProgramLinking(GLuint program);

    static void setupFrameUniforms(GLuint frameUniformsBuffer, GLuint identityFrameUniformsBuffer, int64_t vpMatrix,
                                   const ::Vec3D & origin, double screenPixelAsRealMeterFactor, double timeFrameDeltaSeconds);

    virtual void preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords) override;

    virtual bool usesModelMatrix() override { return true; };

    virtual void setupGlObjects(const std::shared_ptr<::OpenGlContext> &context);

    virtual void clearGlObjects();

    virtual bool isRenderable() { return true; }

    virtual void setBlendMode(BlendMode blendMode) override;

    virtual void setPatternTileOrigin(const ::Vec3D &tileOrigin, double scaleFactor) {}

    void setDrapedDepthToleranceMeters(float toleranceMeters) {
        drapedDepthToleranceMeters = toleranceMeters;
    }

    // Terrain height field (see TerrainHeightField): the level textures are bound by
    // OpenGlContext::bindTerrainField at TERRAIN_FIELD_TEXTURE_UNIT and following, and this GLSL block
    // declares the uniforms plus drapedElevation/sphereElevationOffset for the draped shaders.
    const static int TERRAIN_FIELD_MAX_LEVELS = 12;
    const static int TERRAIN_FIELD_TEXTURE_UNIT = 4;
    const static std::string TERRAIN_FIELD_DEFINITION;

    // GLSL helpers for interpolating render system y (theta) in Web Mercator space inside tessellation
    // evaluation shaders: mercatorY/mercatorTheta and mercatorInterpolatedTheta.
    const static std::string MERCATOR_INTERPOLATION_DEFINITION;

    // GLSL helpers for the terrain field coordinate of a point in a tessellated patch, interpolated from
    // window-relative corners: quadPatchFieldCoordinate/trianglePatchFieldCoordinate for
    // drapedElevationRelative. Requires TERRAIN_FIELD_DEFINITION and MERCATOR_INTERPOLATION_DEFINITION.
    const static std::string TERRAIN_PATCH_FIELD_COORDINATE_DEFINITION;

    const static size_t FRAME_UBO_SIZE = sizeof(GLfloat) * 6 * 4; // mat4, vec4, vec2 (padded for std140!)
    const static GLuint FRAME_UBO_BINDING_POINT = 0;
    const static std::string FRAME_UBO_DEFINITION;
protected:
    void preRender(const std::shared_ptr<::RenderingContextInterface> &context, bool isScreenSpaceCoords, GLuint program);

    constexpr static GLfloat IDENTITY_MATRIX[16] = {1.0, 0.0, 0.0, 0.0,
                                                    0.0, 1.0, 0.0, 0.0,
                                                    0.0, 0.0, 1.0, 0.0,
                                                    0.0, 0.0, 0.0, 1.0};

    struct BaseUniformLocations {
        GLuint frameUniformsBufferBlockIdx = GL_INVALID_INDEX;
        GLint logarithmicDepthUniform = -1;
        GLint drapedDepthToleranceUniform = -1;
    };

    std::unordered_map<GLuint, BaseUniformLocations> baseUniformsProgramMap;
    uint64_t programGeneration = 0;
    float drapedDepthToleranceMeters = 0.0f;
    GLint program = GL_INVALID_INDEX;

    virtual std::string getVertexShader();

    virtual std::string getFragmentShader();

    BlendMode blendMode = BlendMode::NORMAL;
};
