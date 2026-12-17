/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "DataRef.hpp"
#include "MutableTextureHolderInterface.h"
#include "TextureHolderInterface.h"
#include "opengl_wrapper.h"

#include <memory>
#include <mutex>
#include <vector>

class RawTextureHolderOpenGl final : public TextureHolderInterface,
                                      public MutableTextureHolderInterface,
                                      public std::enable_shared_from_this<RawTextureHolderOpenGl> {
public:
    RawTextureHolderOpenGl(::djinni::DataRef rgbaBytes, int32_t width, int32_t height);

    int32_t getImageWidth() override { return width; }
    int32_t getImageHeight() override { return height; }
    int32_t getTextureWidth() override { return width; }
    int32_t getTextureHeight() override { return height; }
    int32_t attachToGraphics() override;
    void syncToGraphics() const;
    djinni::DataRef getRetainedTextureRgbaBytes() override { return rgbaBytes; }
    ::djinni::DataRef getTextureRgbaBytes() override { return rgbaBytes; }
    void uploadTextureRegion(const ::djinni::DataRef &rgbaBytes, int32_t x, int32_t y, int32_t width, int32_t height) override;
    void clearFromGraphics() override;
    std::shared_ptr<TextureHolderInterface> asTextureHolder() override { return shared_from_this(); }

private:
    struct PendingRegion {
        std::vector<uint8_t> bytes;
        int32_t x;
        int32_t y;
        int32_t width;
        int32_t height;
    };

    void flushPendingRegions() const;

    ::djinni::DataRef rgbaBytes;
    int32_t width;
    int32_t height;
    GLuint texture = 0;
    int32_t usageCount = 0;
    mutable std::vector<PendingRegion> pendingRegions;
    mutable std::mutex mutex;
};
