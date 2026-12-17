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

#include "OpenGlRenderTargetInterface.h"
#include "RenderTargetInterface.h"
#include "TextureFilterType.h"
#include "TextureHolderInterface.h"
#include "Color.h"
#include <opengl_wrapper.h>
#include <mutex>
#include <optional>
#include <string>

class OpenGlContext;

class OpenGlRenderTarget : public RenderTargetInterface, public OpenGlRenderTargetInterface, public TextureHolderInterface, public std::enable_shared_from_this<OpenGlRenderTarget> {
public:

    // A fixed-size target ignores the viewport size it is set up or queried with; a float target
    // stores two float channels (terrain height and coverage) instead of a colour image.
    OpenGlRenderTarget(const std::string &name, ::TextureFilterType textureFilter, const ::Color &clearColor, bool usesDepthStencil,
                       std::optional<::Vec2I> fixedSize = std::nullopt, GLenum floatFormat = GL_NONE);

    // The prepass writes logarithmic clip-W depth to RGB and coverage to alpha.
    void configurePackedDepthPrepass();
    GLuint getCurrentFramePackedDepthTexture(uint64_t mainFrameNumber, const Vec2I &viewport);

    // Depth is a texture the mesh composite can sample, not a renderbuffer.
    // Attachment changes are applied on the next GPU setup.
    void configureSampleableDepth();
    int32_t getDepthTextureId();
    // Native backends may reuse this attachment for read-only depth testing.
    int32_t getDepthStencilBufferId();

    // RenderTargetInterface

    virtual /*nullable*/ std::shared_ptr<OpenGlRenderTargetInterface> asGlRenderTargetInterface() override;

    void setCached(bool value) override {
        std::lock_guard<std::mutex> lock(mutex);
        cached = value;
        invalidated = true;
    }
    void invalidate() override {
        std::lock_guard<std::mutex> lock(mutex);
        invalidated = true;
    }
    bool needsRender() override {
        std::lock_guard<std::mutex> lock(mutex);
        return !cached || invalidated || !isSetup || reconfigurationPending;
    }
    void didRender() override {
        std::lock_guard<std::mutex> lock(mutex);
        invalidated = false;
    }
    std::shared_ptr<TextureHolderInterface> getTexture(const Vec2I &size) override {
        setup(size);
        return isSetup ? shared_from_this() : nullptr;
    }
    int32_t getImageWidth() override { return size.x; }
    int32_t getImageHeight() override { return size.y; }
    int32_t getTextureWidth() override { return size.x; }
    int32_t getTextureHeight() override { return size.y; }
    int32_t attachToGraphics() override { return getTextureId(); }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getTextureRgbaBytes() override { return djinni::DataRef(0); }
    void clearFromGraphics() override {} // The render target owns the texture, not its sampling quads.

    // OpenGlRenderTargetInterface

    virtual /*not-null*/ std::shared_ptr<RenderTargetInterface> asRenderTargetInterface() override;

    virtual void setup(const Vec2I &size) override;

    virtual void clear() override;

    virtual void bindFramebuffer(const std::shared_ptr<RenderingContextInterface> &renderingContext) override;

    virtual void unbindFramebuffer() override;

    virtual int32_t getTextureId() override;

private:
    void clearGlData();

    const std::string name;
    const std::optional<::Vec2I> fixedSize;
    const GLenum floatFormat;
    bool packedDepthPrepass = false;
    uint64_t packedDepthFrameNumber = 0;
    bool sampleableDepth = false;
    const TextureFilterType textureFilter;
    Color clearColor;
    bool usesDepthStencil;

    // Set on bindFramebuffer so unbindFramebuffer (no context parameter on the interface) can clear
    // the same context's "currently rendering a depth prepass" flag.
    std::weak_ptr<OpenGlContext> boundContext;

    std::mutex mutex;

    bool isSetup = false;
    bool reconfigurationPending = false;
    bool cached = false;
    bool invalidated = true;

    GLuint framebufferId = 0;
    GLuint textureId = 0;
    GLuint depthStencilBufferId = 0;
    GLuint depthTextureId = 0;
    Vec2I size = Vec2I(0, 0);

    GLfloat tempColorBuffer[4];
    GLint previousDrawFramebuffer = 0;
    GLint previousReadFramebuffer = 0;
    GLint previousViewport[4] = {0, 0, 0, 0};
    bool previousRenderTargetBound = false;
};
