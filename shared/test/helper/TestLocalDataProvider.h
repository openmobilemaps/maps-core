#pragma once
#include "TestData.h"
#include "Tiled2dMapVectorLayerLocalDataProviderInterface.h"

#include <string>
#include <utility>

class TestLocalDataProvider: public Tiled2dMapVectorLayerLocalDataProviderInterface {
public:
    explicit TestLocalDataProvider(const std::unordered_map<std::string, std::string> &&geojsonMapping)
        : geojsonMapping(geojsonMapping) {}

    djinni::Future<DataLoaderResult> loadGeojson(const std::string &sourceName, const std::string &url) override {
        auto promise = ::djinni::Promise<DataLoaderResult>();
        auto it = geojsonMapping.find(sourceName);
        if (it != geojsonMapping.end()) {
            auto data = TestData::readFileToString(("style/" + it->second).c_str());
            promise.setValue(DataLoaderResult(::djinni::DataRef(data), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr));
        } else {
            throw std::runtime_error("Failed to load geojson from file");
        }
        return promise.getFuture();
    }
    std::optional<std::string> getStyleJson() override {
        return std::nullopt;
    }
    djinni::Future<TextureLoaderResult> loadSpriteAsync(const std::string &spriteId, const std::string &url, int32_t scale) override {
        auto promise = ::djinni::Promise<TextureLoaderResult>();
        promise.setValue(TextureLoaderResult(nullptr, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr));
        return promise.getFuture();
    }
    djinni::Future<DataLoaderResult> loadSpriteJsonAsync(const std::string &spriteId, const std::string &url, int32_t scale) override {
        auto promise = ::djinni::Promise<DataLoaderResult>();
        promise.setValue(DataLoaderResult(std::nullopt, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr));
        return promise.getFuture();
    }

private:
    std::unordered_map<std::string, std::string> geojsonMapping;
};
