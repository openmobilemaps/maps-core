/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#include "RawTextureHolderOpenGl.h"

#include <cassert>
#include <cstring>
#include <utility>

RawTextureHolderOpenGl::RawTextureHolderOpenGl(::djinni::DataRef rgbaBytes, int32_t width, int32_t height)
    : rgbaBytes(std::move(rgbaBytes)), width(width), height(height) {
    assert(width > 0 && height > 0);
    assert(this->rgbaBytes.len() == static_cast<size_t>(width) * height * 4);
}

int32_t RawTextureHolderOpenGl::attachToGraphics() {
    std::lock_guard<std::mutex> lock(mutex);
    if (usageCount++ == 0) {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgbaBytes.buf());
    }
    flushPendingRegions();
    return static_cast<int32_t>(texture);
}

void RawTextureHolderOpenGl::syncToGraphics() const {
    std::lock_guard<std::mutex> lock(mutex);
    if (texture == 0 || pendingRegions.empty()) return;

    flushPendingRegions();
}

void RawTextureHolderOpenGl::flushPendingRegions() const {
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (const auto &pending : pendingRegions) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, pending.x, pending.y, pending.width, pending.height,
                        GL_RGBA, GL_UNSIGNED_BYTE, pending.bytes.data());
    }
    pendingRegions.clear();
}

void RawTextureHolderOpenGl::uploadTextureRegion(const ::djinni::DataRef &region, int32_t x, int32_t y, int32_t regionWidth, int32_t regionHeight) {
    std::lock_guard<std::mutex> lock(mutex);
    assert(region.len() == static_cast<size_t>(regionWidth) * regionHeight * 4);
    for (int32_t row = 0; row < regionHeight; ++row) {
        std::memcpy(rgbaBytes.mutableBuf() + (static_cast<size_t>(y + row) * width + x) * 4,
                    region.buf() + static_cast<size_t>(row) * regionWidth * 4,
                    static_cast<size_t>(regionWidth) * 4);
    }
    pendingRegions.push_back({std::vector<uint8_t>(region.buf(), region.buf() + region.len()), x, y, regionWidth, regionHeight});
}

void RawTextureHolderOpenGl::clearFromGraphics() {
    std::lock_guard<std::mutex> lock(mutex);
    assert(usageCount > 0);
    if (--usageCount == 0) {
        glDeleteTextures(1, &texture);
        texture = 0;
    }
}
