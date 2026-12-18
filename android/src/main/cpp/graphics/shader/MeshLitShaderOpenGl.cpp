/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "MeshLitShaderOpenGl.h"
#include "OpenGlContext.h"
#include "Vec3D.h"
#include "MeshShadingParameters.h"

MeshLitShaderOpenGl::MeshLitShaderOpenGl() {
    setShadingParameters(MeshShadingParameters::DEFAULT_PARAMETERS);
}

std::string MeshLitShaderOpenGl::getProgramName() { return programName; }

void MeshLitShaderOpenGl::setupProgram(const std::shared_ptr<RenderingContextInterface> &context) {
    auto openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    int vertexShader = loadShader(GL_VERTEX_SHADER, getVertexShader());
    int fragmentShader = loadShader(GL_FRAGMENT_SHADER, getFragmentShader());
    int program = glCreateProgram();
    glAttachShader(program, vertexShader);
    glDeleteShader(vertexShader);
    glAttachShader(program, fragmentShader);
    glDeleteShader(fragmentShader);
    glLinkProgram(program);
    checkGlProgramLinking(program);
    openGlContext->storeProgram(programName, program);
}

void MeshLitShaderOpenGl::preRender(const std::shared_ptr<RenderingContextInterface> &context, bool isScreenSpaceCoords) {
    BaseShaderProgramOpenGl::preRender(context, isScreenSpaceCoords);
    auto openGlContext = std::static_pointer_cast<OpenGlContext>(context);
    int program = openGlContext->getProgram(programName);
    std::lock_guard<std::mutex> lock(dataMutex);
    glUniform4fv(glGetUniformLocation(program, "vColor"), 1, color.data());
    glUniform4fv(glGetUniformLocation(program, "uSunDirection"), 1, sunDirection.data());
    glUniform4fv(glGetUniformLocation(program, "uCameraPosition"), 1, cameraPosition.data());
    glUniform4fv(glGetUniformLocation(program, "uShadingParameters"), 1, shadingParameters.data());
}

void MeshLitShaderOpenGl::setShadingParameters(const MeshShadingParameters &parameters) {
    std::lock_guard<std::mutex> lock(dataMutex);
    shadingParameters = {static_cast<float>(parameters.ambientStrength), static_cast<float>(parameters.specularStrength),
                         static_cast<float>(parameters.shininess), 0.0f};
}

void MeshLitShaderOpenGl::setColor(float red, float green, float blue, float alpha) {
    std::lock_guard<std::mutex> lock(dataMutex);
    color = {red, green, blue, alpha};
}

void MeshLitShaderOpenGl::setSunPosition(const Vec3D &direction) {
    std::lock_guard<std::mutex> lock(dataMutex);
    sunDirection = {static_cast<float>(direction.x), static_cast<float>(direction.y), static_cast<float>(direction.z), 0.0f};
}

void MeshLitShaderOpenGl::setCameraPosition(const Vec3D &position) {
    std::lock_guard<std::mutex> lock(dataMutex);
    cameraPosition = {static_cast<float>(position.x), static_cast<float>(position.y), static_cast<float>(position.z), 0.0f};
}

std::string MeshLitShaderOpenGl::getVertexShader() {
    return OMMVersionedGlesShaderCodeWithFrameUBO(320 es, 300 es,
        precision highp float;
        uniform vec4 uOriginOffset;
        uniform mat4 umMatrix;
        in vec4 vPosition;
        in vec4 vNormal;
        in vec4 vMaterialColor;
        out vec3 cameraCentricPos;
        out vec3 worldNormal;
        out vec2 uv;
        out vec3 materialColor;
        void main() {
            vec3 cameraCentric = (umMatrix * vec4(vPosition.xyz, 1.0)).xyz + uOriginOffset.xyz;
            gl_Position = uFrameUniforms.vpMatrix * vec4(cameraCentric, 1.0);
            cameraCentricPos = cameraCentric;
            worldNormal = (umMatrix * vec4(vNormal.xyz, 0.0)).xyz;
            uv = vec2(vPosition.w, vNormal.w);
            materialColor = vMaterialColor.rgb;
        }
    );
}

std::string MeshLitShaderOpenGl::getFragmentShader() {
    return OMMVersionedGlesShaderCode(320 es, 300 es,
        precision highp float;
        uniform vec4 vColor;
        uniform vec4 uSunDirection;
        uniform vec4 uCameraPosition;
        uniform vec4 uShadingParameters;
        uniform float uOutputLogDepth;
        uniform sampler2D baseColorMap;
        uniform sampler2D normalMap;
        in vec3 cameraCentricPos;
        in vec3 worldNormal;
        in vec2 uv;
        in vec3 materialColor;
        out vec4 fragmentColor;
        void main() {
            if (vColor.a < 1e-6) { discard; }
            if (uOutputLogDepth > 0.5) {
                // Depth pass: store unbiased log depth in the colour attachment so the
                // composite can read the correct value back for the LEQUAL scene test.
                fragmentColor = vec4(ommFragmentDepth(), 0.0, 0.0, 1.0);
                return;
            }
            vec3 albedo = vColor.rgb * materialColor * texture(baseColorMap, uv).rgb;
            vec3 nTex = texture(normalMap, uv).xyz * 2.0 - 1.0;
            vec3 N = normalize(worldNormal);
            vec3 dp1 = dFdx(cameraCentricPos);
            vec3 dp2 = dFdy(cameraCentricPos);
            vec2 duv1 = dFdx(uv);
            vec2 duv2 = dFdy(uv);
            float det = duv1.x * duv2.y - duv2.x * duv1.y;
            if (abs(det) > 1e-8) {
                vec3 tRaw = dp1 * duv2.y - dp2 * duv1.y;
                if (dot(tRaw, tRaw) > 0.0) {
                    vec3 T = normalize(tRaw);
                    vec3 bRaw = cross(N, T);
                    if (dot(bRaw, bRaw) > 0.0) {
                        vec3 B = normalize(bRaw);
                        vec3 nRaw = T * nTex.x + B * nTex.y + N * nTex.z;
                        if (dot(nRaw, nRaw) > 0.0) {
                            N = normalize(nRaw);
                        }
                    }
                }
            }
            vec3 L = normalize(uSunDirection.xyz);
            float diff = max(dot(N, L), 0.0);
            // Uniform components: ambient strength, specular strength, shininess, padding.
            float ambient = uShadingParameters.x;
            vec3 dielectric = albedo * (ambient + (1.0 - ambient) * diff);
            // Camera and fragment positions share the render origin; only the highlight follows the view.
            vec3 V = normalize(uCameraPosition.xyz - cameraCentricPos);
            float specular = 0.0;
            if (diff > 0.0 && dot(N, V) > 0.0) {
                vec3 H = normalize(L + V);
                specular = uShadingParameters.y * pow(max(dot(N, H), 0.0), uShadingParameters.z);
            }
            vec3 lit = dielectric + vec3(specular);
            fragmentColor = vec4(lit * vColor.a, vColor.a);

            gl_FragDepth = ommFragmentDepth();
        }
    );
}

std::shared_ptr<ShaderProgramInterface> MeshLitShaderOpenGl::asShaderProgramInterface() { return shared_from_this(); }
