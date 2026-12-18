/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "ChronoUtil.h"
#include "OpenGlContext.h"
#include <cstring>
#include <cmath>
#include <algorithm>
#include "OpenGlRenderTarget.h"
#include "BaseShaderProgramOpenGl.h"
#include "Logger.h"
#include "opengl_wrapper.h"

namespace {
std::atomic<uint64_t> nextProgramGeneration{1};
}

OpenGlContext::OpenGlContext()
    : programs()
    , programGeneration(nextProgramGeneration.fetch_add(1, std::memory_order_relaxed))
    , timeCreation(chronoutil::getCurrentTimestamp()) {
}

// RenderingContextInterface

void OpenGlContext::onSurfaceCreated() {
    {
        std::lock_guard lock(geometryDeletionMutex);
        ++geometryGeneration;
        unusedGeometryBuffers.clear();
    }
    // The old GL names may belong to a lost context.
    quadIndexBuffers.fill(0);
    cachedBlendEquation.reset();
    cachedBlendFactors.reset();
    cleanAll();
    setCulling(cullMode);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(backgroundColor.r, backgroundColor.g, backgroundColor.b, backgroundColor.a);
    glClearStencil(0);
}

void OpenGlContext::setViewportSize(const ::Vec2I &size) {
    viewportSize = size;
    glViewport(0, 0, size.x, size.y);

    {
        std::lock_guard<std::mutex> lock(renderTargetMutex);
        for (const auto &target: renderTargets) {
            target.second->setup(size);
        }
    }
}

::Vec2I OpenGlContext::getViewportSize() { return viewportSize; }

void OpenGlContext::setBackgroundColor(const Color &color) {
    backgroundColor = color;
    backgroundColorValid.clear();
}

void OpenGlContext::setupDrawFrame(int64_t vpMatrix, const ::Vec3D & origin, double screenPixelAsRealMeterFactor,
                                   const ::LogarithmicDepthSettings &logarithmicDepthSettings) {
    // Reestablish known GL state at frame boundaries before skipping in-frame repeats.
    cachedBlendEquation.reset();
    cachedBlendFactors.reset();
    setBlendEquation(GL_FUNC_ADD);
    setBlendFunc(GL_ONE, GL_ZERO);

    deleteUnusedGeometryBuffers();
    terrainShaderState.invalidateFieldBindings();
    depthSnapshotPrepared = false;
    externalDepthTexture = 0;
    if (!renderTargetBound) {
        ++mainFrameNumber;
    }
    this->logarithmicDepthSettings = logarithmicDepthSettings;
    if (!renderTargetBound && !backgroundColorValid.test_and_set()) {
        glClearColor(backgroundColor.r, backgroundColor.g, backgroundColor.b, backgroundColor.a);
    }
    GLboolean depthMask = GL_TRUE;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    glDepthMask(GL_TRUE);
    glClearDepthf(1.0f);
    glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glDepthMask(depthMask);
    timeFrameDelta = (chronoutil::getCurrentTimestamp() - timeCreation).count();

    if (frameUniformsBuffer != GL_INVALID_INDEX && identityFrameUniformsBuffer != GL_INVALID_INDEX) {
        BaseShaderProgramOpenGl::setupFrameUniforms(frameUniformsBuffer, identityFrameUniformsBuffer, vpMatrix, origin,
                                                    screenPixelAsRealMeterFactor, timeFrameDelta / 1000.0);
    }
}

bool OpenGlContext::setDepthTestTarget(const std::shared_ptr<RenderTargetInterface> &target) {
    externalDepthTexture = 0;
    if (!target) return true;
    const auto openGlTarget = std::dynamic_pointer_cast<OpenGlRenderTarget>(target);
    if (!openGlTarget || renderTargetBound) return false;

    externalDepthTexture = openGlTarget->getCurrentFramePackedDepthTexture(mainFrameNumber, viewportSize);
    return externalDepthTexture != 0;
}

void OpenGlContext::prepareDepthTexture() {
    if (depthSnapshotPrepared || depthSnapshotBlitFailed || viewportSize.x <= 0 || viewportSize.y <= 0) {
        return;
    }
    depthSnapshotPrepared = true;
    GLint sourceFramebuffer = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &sourceFramebuffer);

    if (depthSnapshotSize != viewportSize || depthSnapshotTexture == 0 || depthSnapshotFramebuffer == 0) {
        if (depthSnapshotTexture != 0) {
            glDeleteTextures(1, &depthSnapshotTexture);
        }
        if (depthSnapshotFramebuffer != 0) {
            glDeleteFramebuffers(1, &depthSnapshotFramebuffer);
        }

        // glBlitFramebuffer for GL_DEPTH_BUFFER_BIT requires *identical* depth formats in ES3. The
        // format of the default framebuffer is not queryable beyond its bit counts (an EGL config
        // with stencil is packed D24S8 in practice), so start from the bits and let a failing blit
        // fall through to the next candidate.
        if (depthSnapshotFormat == 0) {
            GLint depthBits = 0;
            GLint stencilBits = 0;
            glGetIntegerv(GL_DEPTH_BITS, &depthBits);
            glGetIntegerv(GL_STENCIL_BITS, &stencilBits);
            depthSnapshotFormat = stencilBits > 0 ? GL_DEPTH24_STENCIL8
                                  : depthBits > 16 ? GL_DEPTH_COMPONENT24
                                                   : GL_DEPTH_COMPONENT16;
        }
        const bool packedDepthStencil = depthSnapshotFormat == GL_DEPTH24_STENCIL8;
        const GLenum depthPixelFormat = packedDepthStencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT;
        const GLenum depthType = packedDepthStencil                            ? GL_UNSIGNED_INT_24_8
                                 : depthSnapshotFormat == GL_DEPTH_COMPONENT24 ? GL_UNSIGNED_INT
                                                                               : GL_UNSIGNED_SHORT;
        const GLint depthFormat = depthSnapshotFormat;
        glGenTextures(1, &depthSnapshotTexture);
        glBindTexture(GL_TEXTURE_2D, depthSnapshotTexture);
        glTexImage2D(GL_TEXTURE_2D, 0, depthFormat, viewportSize.x, viewportSize.y, 0,
                     depthPixelFormat, depthType, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenFramebuffers(1, &depthSnapshotFramebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, depthSnapshotFramebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, packedDepthStencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                               GL_TEXTURE_2D, depthSnapshotTexture, 0);
        const GLenum none = GL_NONE;
        glDrawBuffers(1, &none);
        glReadBuffer(GL_NONE);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            LogError <<= "Depth snapshot framebuffer incomplete; terrain occlusion of symbols is disabled";
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(sourceFramebuffer));
            return;
        }
        depthSnapshotSize = viewportSize;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(sourceFramebuffer));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, depthSnapshotFramebuffer);
    while (glGetError() != GL_NO_ERROR) {
        // drain unrelated errors so the blit check below only sees its own
    }
    glBlitFramebuffer(0, 0, viewportSize.x, viewportSize.y,
                      0, 0, viewportSize.x, viewportSize.y,
                      GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    const GLenum blitError = glGetError();
    if (blitError == GL_NO_ERROR) {
        packAndReadBackDepthSnapshot(static_cast<GLuint>(sourceFramebuffer));
    } else {
        // wrong guess at the source format: retry with the next candidate on the following frame
        const GLint nextFormat = depthSnapshotFormat == GL_DEPTH24_STENCIL8    ? GL_DEPTH_COMPONENT24
                                 : depthSnapshotFormat == GL_DEPTH_COMPONENT24 ? GL_DEPTH_COMPONENT16
                                                                               : 0;
        LogError <<= "Depth snapshot blit failed (" + std::to_string(blitError) + ") for format " +
                     std::to_string(depthSnapshotFormat) +
                     (nextFormat != 0 ? "; retrying with " + std::to_string(nextFormat)
                                      : "; terrain occlusion of symbols stays disabled");
        depthSnapshotFormat = nextFormat;
        depthSnapshotSize = Vec2I(0, 0); // forces a rebuild of texture and framebuffer
        depthSnapshotBlitFailed = nextFormat == 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(sourceFramebuffer));
    glViewport(0, 0, viewportSize.x, viewportSize.y);
}

namespace {
// ES3 fullscreen-triangle pass encoding the sampled depth into RGBA8 (readable via glReadPixels,
// which GLES forbids for depth attachments)
const char *DEPTH_PACK_VERTEX_SHADER = R"(#version 300 es
out vec2 vUv;
void main() {
    vec2 pos = vec2(float((gl_VertexID & 1) << 2) - 1.0, float((gl_VertexID & 2) << 1) - 1.0);
    vUv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
})";

const char *DEPTH_PACK_FRAGMENT_SHADER = R"(#version 300 es
precision highp float;
uniform sampler2D depthTexture;
in vec2 vUv;
out vec4 outColor;
void main() {
    float depth = min(texture(depthTexture, vUv).r, 0.9999999);
    vec4 encoded = fract(depth * vec4(1.0, 255.0, 65025.0, 16581375.0));
    outColor = encoded - encoded.yzww * vec4(1.0 / 255.0, 1.0 / 255.0, 1.0 / 255.0, 0.0);
})";

GLuint compileDepthPackProgram() {
    const auto compile = [](GLenum type, const char *source) -> GLuint {
        GLuint shader = glCreateShader(type);
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint success = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
        if (success != GL_TRUE) {
            glDeleteShader(shader);
            return 0;
        }
        return shader;
    };
    const GLuint vertexShader = compile(GL_VERTEX_SHADER, DEPTH_PACK_VERTEX_SHADER);
    const GLuint fragmentShader = compile(GL_FRAGMENT_SHADER, DEPTH_PACK_FRAGMENT_SHADER);
    if (vertexShader == 0 || fragmentShader == 0) {
        glDeleteShader(vertexShader);
        glDeleteShader(fragmentShader);
        return 0;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, vertexShader);
    glAttachShader(program, fragmentShader);
    glLinkProgram(program);
    glDeleteShader(vertexShader);
    glDeleteShader(fragmentShader);
    GLint success = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &success);
    if (success != GL_TRUE) {
        glDeleteProgram(program);
        return 0;
    }
    return program;
}
} // namespace

void OpenGlContext::packAndReadBackDepthSnapshot(GLuint sourceFramebuffer) {
    if (depthPackProgram == 0) {
        depthPackProgram = compileDepthPackProgram();
        if (depthPackProgram == 0) {
            return;
        }
    }

    const Vec2I packSize = Vec2I(std::max(viewportSize.x / 4, 1), std::max(viewportSize.y / 4, 1));
    if (depthPackSize != packSize || depthPackTexture == 0 || depthPackFramebuffer == 0) {
        if (depthPackTexture != 0) {
            glDeleteTextures(1, &depthPackTexture);
        }
        if (depthPackFramebuffer != 0) {
            glDeleteFramebuffers(1, &depthPackFramebuffer);
        }
        glGenTextures(1, &depthPackTexture);
        glBindTexture(GL_TEXTURE_2D, depthPackTexture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, packSize.x, packSize.y, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &depthPackFramebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, depthPackFramebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, depthPackTexture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            LogError <<= "Depth pack framebuffer incomplete; terrain occlusion of symbols is disabled";
            return;
        }
        depthPackSize = packSize;
    }
    if (depthReadPbos[0] == 0) {
        glGenBuffers(2, depthReadPbos);
    }

    const GLboolean hadDepthTest = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean hadStencilTest = glIsEnabled(GL_STENCIL_TEST);
    const GLboolean hadBlend = glIsEnabled(GL_BLEND);
    const GLboolean hadScissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean hadCullFace = glIsEnabled(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);

    glBindFramebuffer(GL_FRAMEBUFFER, depthPackFramebuffer);
    glViewport(0, 0, depthPackSize.x, depthPackSize.y);
    glUseProgram(depthPackProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, depthSnapshotTexture);
    glUniform1i(glGetUniformLocation(depthPackProgram, "depthTexture"), 0);
    glBindVertexArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    const int pboIndex = (depthReadPboNewest + 1) % 2;
    const size_t byteCount = (size_t)depthPackSize.x * (size_t)depthPackSize.y * 4;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, depthReadPbos[pboIndex]);
    if (depthReadPboSizes[pboIndex] != depthPackSize) {
        glBufferData(GL_PIXEL_PACK_BUFFER, byteCount, nullptr, GL_STREAM_READ);
    }
    glReadPixels(0, 0, depthPackSize.x, depthPackSize.y, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    depthReadPboSizes[pboIndex] = depthPackSize;
    depthReadPboNewest = pboIndex;

    if (hadDepthTest) glEnable(GL_DEPTH_TEST);
    if (hadStencilTest) glEnable(GL_STENCIL_TEST);
    if (hadBlend) glEnable(GL_BLEND);
    if (hadScissor) glEnable(GL_SCISSOR_TEST);
    if (hadCullFace) glEnable(GL_CULL_FACE);
}

::djinni::DataRef OpenGlContext::getDepthSnapshotData() {
    // Called on the render thread during layer updates, i.e. between frames' GL work
    if (depthReadPboNewest < 0) {
        return ::djinni::DataRef(std::vector<uint8_t>());
    }
    const Vec2I dataSize = depthReadPboSizes[depthReadPboNewest];
    const size_t pixelCount = (size_t)dataSize.x * (size_t)dataSize.y;
    if (pixelCount == 0) {
        return ::djinni::DataRef(std::vector<uint8_t>());
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, depthReadPbos[depthReadPboNewest]);
    const uint8_t *packedBytes;
#ifdef __EMSCRIPTEN__
    std::vector<uint8_t> packedData(pixelCount * 4);
    glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, packedData.size(), packedData.data());
    packedBytes = packedData.data();
#else
    const auto *packed = static_cast<const uint8_t *>(
        glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, pixelCount * 4, GL_MAP_READ_BIT));
    if (!packed) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        return ::djinni::DataRef(std::vector<uint8_t>());
    }
    packedBytes = packed;
#endif
    ::djinni::DataRef result(pixelCount * sizeof(float));
    auto *depths = reinterpret_cast<float *>(result.mutableBuf());
    for (int32_t y = 0; y < dataSize.y; y++) {
        // flip rows: glReadPixels row 0 is the bottom, the snapshot contract wants row 0 at the top
        const uint8_t *sourceRow = packedBytes + (size_t)(dataSize.y - 1 - y) * dataSize.x * 4;
        float *targetRow = depths + (size_t)y * dataSize.x;
        for (int32_t x = 0; x < dataSize.x; x++) {
            const uint8_t *pixel = sourceRow + x * 4;
            const float depth = pixel[0] / 255.0f + pixel[1] / 65025.0f + pixel[2] / 16581375.0f
                                + pixel[3] / 4228250625.0f;
            // GL window depth [0,1] back to NDC z
            targetRow[x] = depth * 2.0f - 1.0f;
        }
    }
#ifndef __EMSCRIPTEN__
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
#endif
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return result;
}

::Vec2I OpenGlContext::getDepthSnapshotSize() {
    return depthReadPboNewest >= 0 ? depthReadPboSizes[depthReadPboNewest] : Vec2I(0, 0);
}

void OpenGlContext::preRenderStencilMask() {
    // Must not touch stencil contents; read passes rely on bits written in earlier passes.
    glEnable(GL_STENCIL_TEST);
}

void OpenGlContext::postRenderStencilMask() { glDisable(GL_STENCIL_TEST); }

void OpenGlContext::clearStencilMask(int32_t clearMask) {
    if (clearMask == 0) {
        return;
    }
    glEnable(GL_STENCIL_TEST);
    glStencilMask(static_cast<GLuint>(clearMask));
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilMask(0xFF);
}

void OpenGlContext::setupStencilWriteMask(int32_t writeMask, int32_t reference) {
    glEnable(GL_STENCIL_TEST);
    glStencilMask(static_cast<GLuint>(writeMask));
    glStencilFunc(GL_ALWAYS, reference, writeMask);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
}

void OpenGlContext::applyScissorRect(const std::optional<::RectI> &scissorRect) {
    if (scissorRect) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(scissorRect->x, scissorRect->y, scissorRect->width, scissorRect->height);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
}

void OpenGlContext::setCulling(RenderingCullMode mode) {
    cullMode = mode;
    switch (mode) {
        case RenderingCullMode::FRONT:
            glEnable(GL_CULL_FACE);
            glCullFace(GL_FRONT);
            break;
        case RenderingCullMode::BACK:
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            break;
        case RenderingCullMode::NONE:
            glDisable(GL_CULL_FACE);
            break;
    }
}

std::shared_ptr<OpenGlRenderingContextInterface> OpenGlContext::asOpenGlRenderingContext() {
    return shared_from_this();
}

std::shared_ptr<RenderTargetInterface> OpenGlContext::getCreateOffscreenRenderTarget(const std::string & name) {
    // Names match TriangleMeshLayer. The color target keeps a depth buffer so the mesh
    // occludes itself, and clears to transparent so the composite can drop empty pixels.
    // The depth target is sampleable so the composite can test against terrain.
    const bool meshColor = name == "triangle_mesh";
    const bool meshDepth = name == "triangle_mesh_depth";
    const Color clearColor = (meshColor || meshDepth) ? Color(0, 0, 0, 0) : Color(0, 0, 0, 1);
    auto target = getCreateRenderTarget(name, TextureFilterType::NEAREST, clearColor, meshColor || meshDepth);
    if (meshDepth) {
        std::static_pointer_cast<OpenGlRenderTarget>(target)->configureSampleableDepth();
    }
    return target->asRenderTargetInterface();
}

void OpenGlContext::deleteOffscreenRenderTarget(const std::string & name) {
    deleteRenderTarget(name);
}

std::vector</*not-null*/ std::shared_ptr<RenderTargetInterface>> OpenGlContext::getOffscreenRenderTargets() {
    std::vector<std::shared_ptr<RenderTargetInterface>> targets;
    for (const auto &entry : getRenderTargets()) {
        targets.push_back(entry->asRenderTargetInterface());
    }
    return targets;
}

namespace {
bool hasGlExtension(const char *name) {
    const char *extensions = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
    return extensions != nullptr && std::strstr(extensions, name) != nullptr;
}
} // namespace

std::shared_ptr<RenderTargetInterface> OpenGlContext::getCreateTerrainHeightFieldTarget(const std::string &name, const ::Vec2I &size) {
    if (!floatTargetsChecked) {
        floatTargetsChecked = true;
        const bool fullFloatTargetsSupported = hasGlExtension("EXT_color_buffer_float");
        if (fullFloatTargetsSupported && hasGlExtension("OES_texture_float_linear")) {
            terrainHeightFieldFormat = GL_RG32F;
        } else if (fullFloatTargetsSupported || hasGlExtension("EXT_color_buffer_half_float")) {
            // Half-float linear filtering is core in OpenGL ES 3 and WebGL 2.
            terrainHeightFieldFormat = GL_RG16F;
        } else {
            LogInfo <<= "OpenGL: no float render targets, the terrain height field is unavailable";
        }
    }
    if (terrainHeightFieldFormat == GL_NONE || size.x <= 0 || size.y <= 0) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(renderTargetMutex);
    const auto &targetEntry = renderTargets.find(name);
    if (targetEntry != renderTargets.end()) {
        return targetEntry->second->asRenderTargetInterface();
    }
    auto renderTarget = std::make_shared<OpenGlRenderTarget>(name, TextureFilterType::LINEAR, Color(0, 0, 0, 0), false, size,
                                                          terrainHeightFieldFormat);
    renderTargets[name] = renderTarget;
    renderTargetOrder.push_back(name);
    terrainHeightFieldTargetNames.insert(name);
    return renderTarget->asRenderTargetInterface();
}

void OpenGlContext::setTerrainHeightField(const std::vector<std::shared_ptr<TextureHolderInterface>> &textures,
                                          const std::vector<::RectD> &windows, float maximumHeight) {
    terrainShaderState.invalidateFieldBindings();
    terrainFieldMaximumHeight = maximumHeight;
    terrainFieldWindows.clear();
    const size_t count = std::min({textures.size(), windows.size(), static_cast<size_t>(BaseShaderProgramOpenGl::TERRAIN_FIELD_MAX_LEVELS)});
    terrainFieldTextures.assign(textures.begin(), textures.begin() + count);
    for (size_t i = 0; i < count; ++i) {
        terrainFieldWindows.push_back({static_cast<float>(windows[i].x), static_cast<float>(windows[i].y),
                                       static_cast<float>(windows[i].width), static_cast<float>(windows[i].height)});
    }
}

float OpenGlContext::terrainDisplacementBound(bool enabled, float heightOffset) const {
    if (!enabled) return 0.0f;
    if (!std::isfinite(heightOffset)) return -1.0f;
    if (hasTerrainHeightField() && (!std::isfinite(terrainFieldMaximumHeight) || terrainFieldMaximumHeight < 0.0f)) return -1.0f;
    return (hasTerrainHeightField() ? terrainFieldMaximumHeight : 0.0f) + std::abs(heightOffset);
}

void OpenGlContext::bindTerrainField(GLuint program, bool displacementEnabled, float heightOffset) {
    static_assert(TerrainShaderStateOpenGl::maxLevels == BaseShaderProgramOpenGl::TERRAIN_FIELD_MAX_LEVELS);
    static_assert(TerrainShaderStateOpenGl::textureUnit == BaseShaderProgramOpenGl::TERRAIN_FIELD_TEXTURE_UNIT);
    terrainShaderState.bindField(program, displacementEnabled, heightOffset, terrainFieldTextures, terrainFieldWindows);
}

// OpenGlRenderingContextInterface

/*not-null*/ std::shared_ptr<OpenGlRenderTargetInterface> OpenGlContext::getCreateRenderTarget(const std::string & name, ::TextureFilterType textureFilter, const ::Color & clearColor, bool usesDepthStencil) {
    std::lock_guard<std::mutex> lock(renderTargetMutex);
    const auto &targetEntry = renderTargets.find(name);
    std::shared_ptr<OpenGlRenderTargetInterface> renderTarget = targetEntry != renderTargets.end() ? targetEntry->second : nullptr;
    if (renderTarget == nullptr) {
        renderTarget = std::make_shared<OpenGlRenderTarget>(name, textureFilter, clearColor, usesDepthStencil);
        renderTargets[name] = renderTarget;
        renderTargetOrder.push_back(name);
    }
    return renderTarget;
}

void OpenGlContext::deleteRenderTarget(const std::string & name) {
    std::lock_guard<std::mutex> lock(renderTargetMutex);
    const auto &target = renderTargets.find(name);
    if (target != renderTargets.end()) {
        target->second->clear();
        renderTargets.erase(target);
        std::erase(renderTargetOrder, name);
    }
    terrainHeightFieldTargetNames.erase(name);
}

std::vector</*not-null*/ std::shared_ptr<OpenGlRenderTargetInterface>> OpenGlContext::getRenderTargets() {
    std::lock_guard<std::mutex> lock(renderTargetMutex);
    std::vector<std::shared_ptr<OpenGlRenderTargetInterface>> targets;
    targets.reserve(renderTargets.size());
    for (const auto &name : renderTargetOrder) {
        if (terrainHeightFieldTargetNames.count(name) != 0) {
            targets.push_back(renderTargets.at(name));
        }
    }
    for (const auto &name : renderTargetOrder) {
        if (terrainHeightFieldTargetNames.count(name) == 0) {
            targets.push_back(renderTargets.at(name));
        }
    }
    return targets;
}


void OpenGlContext::resume() {
    {
        std::lock_guard<std::mutex> lock(renderTargetMutex);
        for (const auto &target: renderTargets) {
            target.second->setup(viewportSize);
        }
    }

    if (frameUniformsBuffer == GL_INVALID_INDEX) {
        glGenBuffers(1, &frameUniformsBuffer);
        glBindBuffer(GL_UNIFORM_BUFFER, frameUniformsBuffer);
        glBufferData(GL_UNIFORM_BUFFER, BaseShaderProgramOpenGl::FRAME_UBO_SIZE, nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }

    if (identityFrameUniformsBuffer == GL_INVALID_INDEX) {
        glGenBuffers(1, &identityFrameUniformsBuffer);
        glBindBuffer(GL_UNIFORM_BUFFER, identityFrameUniformsBuffer);
        glBufferData(GL_UNIFORM_BUFFER, BaseShaderProgramOpenGl::FRAME_UBO_SIZE, nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
    }
}

void OpenGlContext::pause() {
    deleteUnusedGeometryBuffers();
    {
        std::lock_guard<std::mutex> lock(renderTargetMutex);
        for (const auto &target: renderTargets) {
            target.second->clear();
        }
    }

    if (frameUniformsBuffer != GL_INVALID_INDEX) {
        glDeleteBuffers(1, &frameUniformsBuffer);
        frameUniformsBuffer = GL_INVALID_INDEX;
    }

    if (identityFrameUniformsBuffer != GL_INVALID_INDEX) {
        glDeleteBuffers(1, &identityFrameUniformsBuffer);
        identityFrameUniformsBuffer = GL_INVALID_INDEX;
    }
}

// OpenGlContext

int OpenGlContext::getProgram(const std::string &name) {
    auto p = programs.find(name);
    if (p == programs.end()) {
        return 0;
    } else {
        return p->second;
    }
}

void OpenGlContext::storeProgram(const std::string &name, int program) {
    auto p = programs.find(name);
    if (p != programs.end()) {
        glDeleteProgram(program);
    } else {
        programs[name] = program;
    }
}

void OpenGlContext::deferGeometryBufferDeletion(GLuint vertices, GLuint indices, uint64_t generation) {
    std::lock_guard lock(geometryDeletionMutex);
    if (generation == geometryGeneration) {
        unusedGeometryBuffers.push_back(vertices);
        unusedGeometryBuffers.push_back(indices);
    }
}

void OpenGlContext::deleteUnusedGeometryBuffers() {
    std::lock_guard lock(geometryDeletionMutex);
    glDeleteBuffers(static_cast<GLsizei>(unusedGeometryBuffers.size()), unusedGeometryBuffers.data());
    unusedGeometryBuffers.clear();
}

GLsizei OpenGlContext::bindQuadIndexBuffer(int32_t subdivision, GLuint &privateBuffer) {
    const int segments = 1 << subdivision;
    const GLsizei indexCount = segments * segments * 6;
    const bool shared = static_cast<size_t>(subdivision) < quadIndexBuffers.size();
    GLuint &buffer = shared ? quadIndexBuffers[subdivision] : privateBuffer;
    if (shared && buffer != 0) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
        return indexCount;
    }

    std::vector<GLushort> indices(indexCount);
    if (subdivision == 0) {
        indices = {0, 1, 2, 0, 2, 3};
    } else {
        auto *index = indices.data();
        for (int column = 0; column < segments; ++column) {
            for (int row = 0; row < segments; ++row) {
                const int base = column * (segments + 1) + row;
                const int next = base + segments + 1;
                *index++ = base;
                *index++ = base + 1;
                *index++ = next + 1;
                *index++ = base;
                *index++ = next + 1;
                *index++ = next;
            }
        }
    }
    if (buffer == 0) {
        glGenBuffers(1, &buffer);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(GLushort) * indices.size(), indices.data(), GL_STATIC_DRAW);
    return indexCount;
}

void OpenGlContext::cleanAll() {
    deleteUnusedGeometryBuffers();
    glDeleteBuffers(static_cast<GLsizei>(quadIndexBuffers.size()), quadIndexBuffers.data());
    quadIndexBuffers.fill(0);
    {
        std::lock_guard<std::mutex> lock(renderTargetMutex);
        for (const auto &target: renderTargets) {
            target.second->clear();
        }
    }


    for (const auto &program: programs) {
        GLuint programId = program.second;
        glDeleteProgram(programId);
    }

    programs.clear();
    programGeneration = nextProgramGeneration.fetch_add(1, std::memory_order_relaxed);
    terrainShaderState.clear();

    if (depthSnapshotTexture != 0) {
        glDeleteTextures(1, &depthSnapshotTexture);
        depthSnapshotTexture = 0;
    }
    if (depthSnapshotFramebuffer != 0) {
        glDeleteFramebuffers(1, &depthSnapshotFramebuffer);
        depthSnapshotFramebuffer = 0;
    }
    depthSnapshotSize = Vec2I(0, 0);
    depthSnapshotBlitFailed = false;
    depthSnapshotFormat = 0;

    if (depthPackProgram != 0) {
        glDeleteProgram(depthPackProgram);
        depthPackProgram = 0;
    }
    if (depthPackTexture != 0) {
        glDeleteTextures(1, &depthPackTexture);
        depthPackTexture = 0;
    }
    if (depthPackFramebuffer != 0) {
        glDeleteFramebuffers(1, &depthPackFramebuffer);
        depthPackFramebuffer = 0;
    }
    depthPackSize = Vec2I(0, 0);
    if (depthReadPbos[0] != 0) {
        glDeleteBuffers(2, depthReadPbos);
        depthReadPbos[0] = 0;
        depthReadPbos[1] = 0;
    }
    depthReadPboSizes[0] = Vec2I(0, 0);
    depthReadPboSizes[1] = Vec2I(0, 0);
    depthReadPboNewest = -1;
}

float OpenGlContext::getAspectRatio() {
    return viewportSize.x / (float) viewportSize.y;
}

int64_t OpenGlContext::getDeltaTimeMs() {
    return timeFrameDelta;
}

GLuint OpenGlContext::getFrameUniformsBuffer(bool isScreenSpaceCoords) {
    return isScreenSpaceCoords ? identityFrameUniformsBuffer : frameUniformsBuffer;
}

void OpenGlContext::setBlendEquation(GLenum equation) {
    if (!cachedBlendEquation || *cachedBlendEquation != equation) {
        glBlendEquation(equation);
        cachedBlendEquation = equation;
    }
}

void OpenGlContext::setBlendFunc(GLenum source, GLenum destination) {
    setBlendFuncSeparate(source, destination, source, destination);
}

void OpenGlContext::setBlendFuncSeparate(GLenum sourceRgb, GLenum destinationRgb, GLenum sourceAlpha,
                                         GLenum destinationAlpha) {
    const std::array<GLenum, 4> factors = {sourceRgb, destinationRgb, sourceAlpha, destinationAlpha};
    if (!cachedBlendFactors || *cachedBlendFactors != factors) {
        glBlendFuncSeparate(sourceRgb, destinationRgb, sourceAlpha, destinationAlpha);
        cachedBlendFactors = factors;
    }
}
