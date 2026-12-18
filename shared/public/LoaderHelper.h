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

#include "LoaderInterface.h"
#include "TextureLoaderResult.h"
#include "DataLoaderResult.h"
#include "Future.hpp"

class GraphicsObjectFactoryInterface;

class LoaderHelper {
public:
    static TextureLoaderResult transferToNativeTexture(
        TextureLoaderResult result, const std::shared_ptr<GraphicsObjectFactoryInterface> &graphicsFactory);

    static DataLoaderResult loadData(const std::string &url, const std::optional<std::string> &etag,
                                     const std::vector<std::shared_ptr<LoaderInterface>> &loaders) {
        for (auto loaderIterator = loaders.begin(); loaderIterator != loaders.end(); loaderIterator++) {
            try {
                auto result = (*loaderIterator)->loadData(url, etag);
                if (result.status != LoaderStatus::NOOP || loaderIterator == loaders.end()) {
                    return result;
                }
            } catch(...) {
                return DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::ERROR_OTHER, "exception", nullptr);
            }
        }
        return DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr);
    }

    static TextureLoaderResult loadTexture(const std::string &url, const std::optional<std::string> &etag,
                                           const std::vector<std::shared_ptr<LoaderInterface>> &loaders, bool generateMipmaps = false, bool premultiplyAlpha = true) {
        for (auto loaderIterator = loaders.begin(); loaderIterator != loaders.end(); loaderIterator++) {
            try {
                auto result = (*loaderIterator)->loadTexture(url, etag, generateMipmaps, premultiplyAlpha);
                if (result.status != LoaderStatus::NOOP || loaderIterator == loaders.end()) {
                    return result;
                }
            } catch(...) {
                return TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER, "exception", nullptr);
            }
        }
        return TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr);
    }

    static ::djinni::Future<::TextureLoaderResult> loadTextureAsync(const std::string &url, const std::optional<std::string> &etag,
                                           const std::vector<std::shared_ptr<LoaderInterface>> &loaders, bool generateMipmaps = false, bool premultiplyAlpha = true) {
        auto promise = std::make_shared<::djinni::Promise<::TextureLoaderResult>>();
        loadTextureAsyncInternal(url, etag, loaders, 0, promise, generateMipmaps, premultiplyAlpha);
        return promise->getFuture();
    }

    static ::djinni::Future<::DataLoaderResult> loadDataAsync(const std::string &url, const std::optional<std::string> &etag, const std::vector<std::shared_ptr<LoaderInterface>> &loaders) {
        auto promise = std::make_shared<::djinni::Promise<::DataLoaderResult>>();
        try {
            loadDataAsyncInternal(url, etag, loaders, 0, promise);
        } catch (...) {
            promise->setException(std::current_exception());
        }
        return promise->getFuture();
    }

private:
    static void loadTextureAsyncInternal(const std::string &url, const std::optional<std::string> &etag, const std::vector<std::shared_ptr<LoaderInterface>> &loaders, size_t loaderIndex, const std::shared_ptr<::djinni::Promise<::TextureLoaderResult>> promise, bool generateMipmaps, bool premultiplyAlpha) {
        if (loaderIndex >= loaders.size()) {
            promise->setValue(TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr));
        } else {
            loaders[loaderIndex]->loadTextureAsync(url, etag, generateMipmaps, premultiplyAlpha).then([url, etag, generateMipmaps, premultiplyAlpha, &loaders, loaderIndex, promise](::djinni::Future<::TextureLoaderResult> result) {
                const auto textureResult = result.get();
                if (textureResult.status != LoaderStatus::NOOP || loaderIndex == loaders.size() - 1) {
                    promise->setValue(textureResult);
                } else {
                    loadTextureAsyncInternal(url, etag, loaders, loaderIndex + 1, promise, generateMipmaps, premultiplyAlpha);
                }
            });
        }
    }

    static void loadDataAsyncInternal(const std::string &url, const std::optional<std::string> &etag, const std::vector<std::shared_ptr<LoaderInterface>> &loaders, size_t loaderIndex, const std::shared_ptr<::djinni::Promise<::DataLoaderResult>> promise) {
        if (loaderIndex >= loaders.size()) {
            promise->setValue(DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::NOOP, std::nullopt, nullptr));
        } else {
            // Retain only fallback loaders. The active loader may own the pending promise;
            // capturing it in its own continuation would keep both alive indefinitely.
            std::vector<std::shared_ptr<LoaderInterface>> remaining(loaders.begin() + loaderIndex + 1, loaders.end());
            loaders[loaderIndex]->loadDataAsync(url, etag).then([url, etag, remaining = std::move(remaining), promise](::djinni::Future<::DataLoaderResult> result) {
                try {
                    const auto dataResult = result.get();
                    if (dataResult.status != LoaderStatus::NOOP || remaining.empty()) {
                        promise->setValue(dataResult);
                    } else {
                        loadDataAsyncInternal(url, etag, remaining, 0, promise);
                    }
                } catch (...) {
                    promise->setException(std::current_exception());
                }
            });
        }
    }
};
