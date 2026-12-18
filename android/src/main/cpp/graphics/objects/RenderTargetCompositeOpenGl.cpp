/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "RenderTargetCompositeOpenGl.h"
#include "BaseShaderProgramOpenGl.h"
#include "Logger.h"
#include "OpenGlContext.h"
#include "OpenGlRenderTarget.h"
#include "RenderingContextInterface.h"
#include <algorithm>
#include <string>

namespace {

GLuint compileShader(GLenum type, const std::string &shaderCode) {
    GLuint shader = glCreateShader(type);
    const char *source = shaderCode.c_str();
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_FALSE) {
        GLint length = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        std::string log(static_cast<size_t>(std::max(length, 1)), '\0');
        glGetShaderInfoLog(shader, length, nullptr, log.data());
        LogError << "RenderTargetComposite shader failed: " << log <<= ".";
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

} // namespace

bool RenderTargetCompositeOpenGl::isReady() { return ready; }

void RenderTargetCompositeOpenGl::setup(const std::shared_ptr<RenderingContextInterface> &) {
    std::lock_guard<std::mutex> lock(mutex);
    if (ready) {
        return;
    }
    const std::string vertexShaderCode = OMMVersionedGlesShaderCode(320 es, 300 es,
        void main() {
            vec2 position = vec2(-1.0, -1.0);
            if (gl_VertexID == 1) position = vec2(3.0, -1.0);
            else if (gl_VertexID == 2) position = vec2(-1.0, 3.0);
            gl_Position = vec4(position, 0.0, 1.0);
        }
    );
    const std::string fragmentShaderCode = OMMVersionedGlesShaderCode(320 es, 300 es,
        precision highp float;
        uniform highp sampler2D colorTexture;
        uniform highp sampler2D depthTexture;
        out vec4 fragmentColor;
        void main() {
            ivec2 texel = ivec2(gl_FragCoord.xy);
            vec4 color = texelFetch(colorTexture, texel, 0);
            if (color.a <= 0.0) discard;
            fragmentColor = color;
            gl_FragDepth = texelFetch(depthTexture, texel, 0).r;
        }
    );
    GLuint vertexShader = compileShader(GL_VERTEX_SHADER, vertexShaderCode);
    GLuint fragmentShader = compileShader(GL_FRAGMENT_SHADER, fragmentShaderCode);
    if (vertexShader == 0 || fragmentShader == 0) {
        if (vertexShader != 0) glDeleteShader(vertexShader);
        if (fragmentShader != 0) glDeleteShader(fragmentShader);
        return;
    }
    program = glCreateProgram();
    glAttachShader(program, vertexShader);
    glAttachShader(program, fragmentShader);
    glLinkProgram(program);
    glDeleteShader(vertexShader);
    glDeleteShader(fragmentShader);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {
        GLint length = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
        std::string log(static_cast<size_t>(std::max(length, 1)), '\0');
        glGetProgramInfoLog(program, length, nullptr, log.data());
        LogError << "RenderTargetComposite program failed: " << log <<= ".";
        glDeleteProgram(program);
        program = 0;
        return;
    }
    colorTextureHandle = glGetUniformLocation(program, "colorTexture");
    depthTextureHandle = glGetUniformLocation(program, "depthTexture");
    glGenVertexArrays(1, &vertexArray);
    ready = true;
}

void RenderTargetCompositeOpenGl::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    if (program != 0) {
        glDeleteProgram(program);
        program = 0;
    }
    if (vertexArray != 0) {
        glDeleteVertexArrays(1, &vertexArray);
        vertexArray = 0;
    }
    ready = false;
}

void RenderTargetCompositeOpenGl::render(const std::shared_ptr<RenderingContextInterface> &context, const RenderPassConfig &,
                                         int64_t, int64_t, const Vec3D &, bool, double, bool isScreenSpaceCoords) {
    const auto openGlContext = std::dynamic_pointer_cast<OpenGlContext>(context);
    if (!isScreenSpaceCoords || !openGlContext) {
        return;
    }
    std::shared_ptr<RenderTargetInterface> colorTarget;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!ready) {
            return;
        }
        colorTarget = sourceTarget;
    }
    auto color = std::dynamic_pointer_cast<OpenGlRenderTarget>(colorTarget);
    auto depthTarget = openGlContext->getCreateOffscreenRenderTarget("triangle_mesh_depth");
    auto depth = std::dynamic_pointer_cast<OpenGlRenderTarget>(depthTarget);
    if (!color || !depth) {
        return;
    }
    const GLuint colorTexture = static_cast<GLuint>(color->getTextureId());
    // Logarithmic depth is stored in the depth target's float color attachment.
    const GLuint depthTexture = static_cast<GLuint>(depth->getTextureId());
    if (colorTexture == 0 || depthTexture == 0) {
        return;
    }

    GLboolean depthTestWasEnabled = glIsEnabled(GL_DEPTH_TEST);
    GLboolean blendWasEnabled = glIsEnabled(GL_BLEND);
    GLboolean cullWasEnabled = glIsEnabled(GL_CULL_FACE);
    GLboolean depthMask = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);

    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    openGlContext->setBlendEquation(GL_FUNC_ADD);
    openGlContext->setBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);

    glUseProgram(program);
    glBindVertexArray(vertexArray);
    glUniform1i(colorTextureHandle, 0);
    glUniform1i(depthTextureHandle, 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, colorTexture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depthTexture);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);

    glDepthMask(depthMask);
    if (!depthTestWasEnabled) {
        glDisable(GL_DEPTH_TEST);
    }
    if (!blendWasEnabled) {
        glDisable(GL_BLEND);
    }
    if (cullWasEnabled) {
        glEnable(GL_CULL_FACE);
    }
}

void RenderTargetCompositeOpenGl::setIsInverseMasked(bool) {}

void RenderTargetCompositeOpenGl::setDebugLabel(const std::string &) {}

void RenderTargetCompositeOpenGl::setSourceRenderTarget(const std::shared_ptr<RenderTargetInterface> &target) {
    std::lock_guard<std::mutex> lock(mutex);
    sourceTarget = target;
}

std::shared_ptr<GraphicsObjectInterface> RenderTargetCompositeOpenGl::asGraphicsObject() { return shared_from_this(); }
