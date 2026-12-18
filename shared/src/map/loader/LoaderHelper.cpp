/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "LoaderHelper.h"
#include "GraphicsObjectFactoryInterface.h"
#include "MutableTextureHolderInterface.h"
#include <limits>

TextureLoaderResult LoaderHelper::transferToNativeTexture(TextureLoaderResult textureResult, const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory) {
    if (textureResult.status != LoaderStatus::OK || !textureResult.data || !graphicsFactory) return textureResult;
    try {
        const auto &texture = textureResult.data;
        const int width = texture->getTextureWidth();
        const int height = texture->getTextureHeight();

        if (width <= 0 || height <= 0 || texture->getImageWidth() != width || texture->getImageHeight() != height ||
            static_cast<size_t>(width) > std::numeric_limits<size_t>::max() / 4 / static_cast<size_t>(height)) {
            return textureResult;
        }


        const size_t byteCount = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
        const auto pixels = texture->getTextureRgbaBytes();
        if (pixels.len() != byteCount) return textureResult;
        const auto *bytes = pixels.buf();

        const djinni::DataRef nativePixels(bytes, byteCount);
        const auto mutableTexture = graphicsFactory->createMutableTextureHolder(nativePixels, width, height);
        if (!mutableTexture) return textureResult;
        if (auto replacement = mutableTexture->asTextureHolder()) {
            textureResult.data = std::move(replacement);
        }
    } catch (...) {
        // Fallback to provided texture
    }
    return textureResult;
}
