/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "OpenGlRenderTarget.h"
#include "OpenGlContext.h"
#include "RenderConfigInterface.h"
#include "Logger.h"

#include <stdexcept>

OpenGlRenderTarget::OpenGlRenderTarget(const std::string &name, ::TextureFilterType textureFilter, const ::Color &clearColor, bool usesDepthStencil,
                                       std::optional<::Vec2I> fixedSize, GLenum floatFormat)
        : name(name)
        , fixedSize(fixedSize)
        , floatFormat(floatFormat)
        , textureFilter(textureFilter), clearColor(clearColor), usesDepthStencil(usesDepthStencil) {}

void OpenGlRenderTarget::configurePackedDepthPrepass() {
    std::lock_guard<std::mutex> lock(mutex);
    if (packedDepthPrepass) {
        return;
    }
    if (isSetup && !usesDepthStencil) {
        reconfigurationPending = true;
    }
    packedDepthPrepass = true;
    clearColor = Color(0, 0, 0, 0);
    usesDepthStencil = true;
    invalidated = true;
}

void OpenGlRenderTarget::configureSampleableDepth() {
    std::lock_guard<std::mutex> lock(mutex);
    if (sampleableDepth) {
        return;
    }
    if (isSetup) {
        reconfigurationPending = true;
    }
    sampleableDepth = true;
    usesDepthStencil = true;
    invalidated = true;
}

// RenderTargetInterface

std::shared_ptr<OpenGlRenderTargetInterface> OpenGlRenderTarget::asGlRenderTargetInterface() {
    return shared_from_this();
}

// OpenGlRenderTargetInterface

std::shared_ptr<RenderTargetInterface> OpenGlRenderTarget::asRenderTargetInterface() {
    return shared_from_this();
}

void OpenGlRenderTarget::setup(const Vec2I &requestedSize) {
    std::lock_guard<std::mutex> lock(mutex);
    const Vec2I size = fixedSize.value_or(requestedSize);
    if (isSetup && (reconfigurationPending || size.x != this->size.x || size.y != this->size.y)) {
        clearGlData();
    }

    if (!isSetup) {
        GLint drawFramebuffer = 0, readFramebuffer = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
        invalidated = true;
        glGenFramebuffers(1, &framebufferId);
        glGenTextures(1, &textureId);
        if (sampleableDepth) {
            glGenTextures(1, &depthTextureId);
        } else if (usesDepthStencil) {
            glGenRenderbuffers(1, &depthStencilBufferId);
        }
        this->size = size;

        glBindTexture(GL_TEXTURE_2D, textureId);
        if (floatFormat) {
            glTexImage2D(GL_TEXTURE_2D, 0, floatFormat, size.x, size.y, 0, GL_RG, GL_FLOAT, nullptr);
        } else if (sampleableDepth) {
            // The depth pass stores logarithmic gl_FragDepth here. A depth-component
            // texture does not reliably return that value on GLES. Half float collapses
            // nearby shells onto one value, which shows up as z-fighting.
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, size.x, size.y, 0, GL_RGBA, GL_FLOAT, nullptr);
        } else {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, size.x, size.y, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLint filterParam = textureFilter == TextureFilterType::LINEAR ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filterParam);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filterParam);
        if (usesDepthStencil || sampleableDepth) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }

        if (sampleableDepth) {
            glBindTexture(GL_TEXTURE_2D, depthTextureId);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size.x, size.y, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        } else if (usesDepthStencil) {
            // iOS sorts the mesh in depth32Float. A 24-bit unorm buffer quantizes
            // logarithmic gl_FragDepth so overlapping shells z-fight.
            glBindRenderbuffer(GL_RENDERBUFFER, depthStencilBufferId);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH32F_STENCIL8, size.x, size.y);
        }

        glBindFramebuffer(GL_FRAMEBUFFER, framebufferId);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textureId, 0);
        if (sampleableDepth) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTextureId, 0);
        } else if (usesDepthStencil) {
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depthStencilBufferId);
        }

        if (!sampleableDepth && usesDepthStencil && glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glBindRenderbuffer(GL_RENDERBUFFER, depthStencilBufferId);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, size.x, size.y);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depthStencilBufferId);
        }

        if (sampleableDepth && glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            // RGBA32F is not a color-renderable format on every GLES driver.
            glBindTexture(GL_TEXTURE_2D, textureId);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, size.x, size.y, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filterParam);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filterParam);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textureId, 0);
        }

        if (sampleableDepth && glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            // DEPTH_COMPONENT24 is not accepted as a texture on every GLES driver.
            glBindTexture(GL_TEXTURE_2D, depthTextureId);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, size.x, size.y, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTextureId, 0);
        }

        if (sampleableDepth && glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glBindTexture(GL_TEXTURE_2D, textureId);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, size.x, size.y, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textureId, 0);
        }

        if(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            isSetup = true;
            reconfigurationPending = false;
        } else {
            LogError << "Setup of framebuffer (w=" << size.x << ", h=" << size.y <<= ") failed!";
            clearGlData();
        }

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFramebuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, readFramebuffer);
    }
}

void OpenGlRenderTarget::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    clearGlData();
}

void OpenGlRenderTarget::clearGlData() {
    // Mutex locking by caller
    // Allocation can fail before isSetup becomes true. Release partial allocations too.
    if (textureId) glDeleteTextures(1, &textureId);
    if (framebufferId) glDeleteFramebuffers(1, &framebufferId);
    if (depthTextureId) glDeleteTextures(1, &depthTextureId);
    if (depthStencilBufferId) glDeleteRenderbuffers(1, &depthStencilBufferId);
    textureId = framebufferId = depthStencilBufferId = depthTextureId = 0;
    packedDepthFrameNumber = 0;
    isSetup = false;
}

void OpenGlRenderTarget::bindFramebuffer(const std::shared_ptr<RenderingContextInterface> &renderingContext) {
    // Lazy setup
    setup(renderingContext->getViewportSize());

    std::lock_guard<std::mutex> lock(mutex);
    if (!isSetup) throw std::runtime_error("Cannot bind an incomplete render target");

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDrawFramebuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousReadFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    const auto context = std::dynamic_pointer_cast<OpenGlContext>(renderingContext);
    if (packedDepthPrepass) {
        packedDepthFrameNumber = context ? context->mainFrameNumber + 1 : 0;
        invalidated = true;
    }

    if (context) {
        boundContext = context;
        previousRenderTargetBound = context->renderTargetBound;
        context->renderTargetBound = true;
        context->setPackedDepthPrepass(packedDepthPrepass);
    }

    // Get current clear color
    glGetFloatv(GL_COLOR_CLEAR_VALUE, tempColorBuffer);

    glBindFramebuffer(GL_FRAMEBUFFER, framebufferId);
    glViewport(0, 0, size.x, size.y);
    glClearColor(clearColor.r, clearColor.g, clearColor.b, clearColor.a);
    if (usesDepthStencil) {
        GLboolean depthMask = GL_TRUE;
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        glDepthMask(GL_TRUE);
        glClearDepthf(1.0f);
        glClear(sampleableDepth ? (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
                                : (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT));
        glDepthMask(depthMask);
    } else {
        glClear(GL_COLOR_BUFFER_BIT);
    }
}

void OpenGlRenderTarget::unbindFramebuffer() {
    std::lock_guard<std::mutex> lock(mutex);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previousDrawFramebuffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, previousReadFramebuffer);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    if (auto context = boundContext.lock()) {
        context->renderTargetBound = previousRenderTargetBound;
        if (packedDepthPrepass) context->setPackedDepthPrepass(false);
    }
    boundContext.reset();
    // Restore previous clear color
    glClearColor(tempColorBuffer[0], tempColorBuffer[1],
                 tempColorBuffer[2], tempColorBuffer[3]);
}

GLuint OpenGlRenderTarget::getCurrentFramePackedDepthTexture(uint64_t mainFrameNumber, const Vec2I &viewport) {
    std::lock_guard<std::mutex> lock(mutex);
    if (!packedDepthPrepass || invalidated || reconfigurationPending || packedDepthFrameNumber != mainFrameNumber ||
        size.x != viewport.x || size.y != viewport.y) {
        return 0;
    }
    return textureId;
}

int32_t OpenGlRenderTarget::getTextureId() {
    std::lock_guard<std::mutex> lock(mutex);
    return (int32_t) textureId;
}

int32_t OpenGlRenderTarget::getDepthStencilBufferId() {
    std::lock_guard<std::mutex> lock(mutex);
    return static_cast<int32_t>(depthStencilBufferId);
}

int32_t OpenGlRenderTarget::getDepthTextureId() {
    std::lock_guard<std::mutex> lock(mutex);
    return (int32_t) depthTextureId;
}
