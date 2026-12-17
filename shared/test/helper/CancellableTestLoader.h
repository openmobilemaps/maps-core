#pragma once
#include "LoaderInterface.h"
#include "TextureLoaderResult.h"
#include "DataLoaderResult.h"
#include <catch2/catch_test_macros.hpp>
#include <cassert>
#include <cstdlib>

class CancellableTestLoader : public LoaderInterface {
  public:
    TextureLoaderResult loadTexture(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        assert(false);
        std::abort();
    }

    ::djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &,
                                                           const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        assert(false);
        std::abort();
    }

    DataLoaderResult loadData(const std::string &url, const std::optional<std::string> &etag) override {
        return loadDataAsync(url, etag).get();
    }

    ::djinni::Future<DataLoaderResult> loadDataAsync(const std::string &,
                                                     const std::optional<std::string> &) override {
        pending = std::make_shared<::djinni::Promise<DataLoaderResult>>();
        return pending->getFuture();
    }

    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }

    void cancel(const std::string &) override {
        REQUIRE(pending);
        auto cancelled = std::move(pending);
        cancelled->setValue(DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_OTHER, "Cancelled", nullptr});
    }

  private:
    std::shared_ptr<::djinni::Promise<DataLoaderResult>> pending;
};
