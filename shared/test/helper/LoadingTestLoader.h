#pragma once

#include "LoaderInterface.h"
#include "DataLoaderResult.h"
#include "TextureLoaderResult.h"
#include <functional>
#include <vector>

class LoadingTestLoader : public LoaderInterface {
public:
    std::function<DataLoaderResult(const std::string &)> response = [](const auto &) {
        return DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_NETWORK, std::nullopt, nullptr};
    };
    std::vector<std::string> requests;

    DataLoaderResult loadData(const std::string &url, const std::optional<std::string> &) override {
        requests.push_back(url);
        return response(url);
    }
    djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url, const std::optional<std::string> &etag) override {
        djinni::Promise<DataLoaderResult> promise;
        promise.setValue(loadData(url, etag));
        return promise.getFuture();
    }
    TextureLoaderResult loadTexture(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        return {nullptr, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr};
    }
    djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &url, const std::optional<std::string> &etag, bool generateMipmaps, bool premultiplyAlpha) override {
        djinni::Promise<TextureLoaderResult> promise;
        promise.setValue(loadTexture(url, etag, generateMipmaps, premultiplyAlpha));
        return promise.getFuture();
    }
    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }
    void cancel(const std::string &) override {}
};
