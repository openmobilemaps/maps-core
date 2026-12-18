#pragma once

#include "TestLocalDataProvider.h"
#include <stdexcept>

class LoadingProvider : public TestLocalDataProvider {
public:
    explicit LoadingProvider(const std::string &style) : TestLocalDataProvider({}), style(style) {}
    std::optional<std::string> style;
    bool throws = false;
    bool throwsOnSpriteJson = false;
    int spriteJsonAttempts = 0;
    std::optional<std::string> getStyleJson() override {
        if (throws) throw std::runtime_error("Provider failed");
        return style;
    }
    djinni::Future<DataLoaderResult> loadSpriteJsonAsync(const std::string &spriteId, const std::string &url, int32_t scale) override {
        ++spriteJsonAttempts;
        if (throwsOnSpriteJson) throw std::runtime_error("Sprite provider failed");
        return TestLocalDataProvider::loadSpriteJsonAsync(spriteId, url, scale);
    }
};
