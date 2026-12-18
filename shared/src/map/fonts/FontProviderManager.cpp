/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#include "FontProviderManager.h"

#include "FontData.h"
#include "FontGlyph.h"
#include "FontWrapper.h"
#include "GraphicsObjectFactoryInterface.h"
#include "LoaderHelper.h"
#include "Logger.h"
#include "MutableTextureHolderInterface.h"
#include "Quad2dD.h"
#include "TextHelper.h"
#include "Vec2D.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <exception>
#include <iomanip>
#include <iterator>
#include <sstream>

namespace {
constexpr uint32_t glyphsPerRange = 256;
constexpr uint32_t sdfBorder = GlyphPbfParser::borderSize;
constexpr uint32_t sdfSourceEdge = 192;
constexpr double fontSize = 24.0;
// Glyph `top` is measured from the font ascender, so a glyph without a bitmap carries -ascender.
// Fallbacks for a font stack whose loaded ranges contain no such glyph.
constexpr double defaultAscender = 22.0;
constexpr double defaultDescender = 6.0;
constexpr int32_t sharedAtlasSize = 1024;
constexpr size_t maxCachedAtlasPages = 4;

std::string join(const std::vector<std::string> &values, const char *separator) {
    std::ostringstream result;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) result << separator;
        result << values[i];
    }
    return result.str();
}

std::string encodePathSegment(const std::string &value) {
    std::ostringstream encoded;
    encoded << std::uppercase << std::hex;
    for (const auto character : value) {
        const auto byte = static_cast<uint8_t>(character);
        if (std::isalnum(static_cast<unsigned char>(byte)) || byte == '-' || byte == '_' || byte == '.' || byte == '~' || byte == ',') {
            encoded << character;
        } else {
            encoded << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(byte);
        }
    }
    return encoded.str();
}

void replaceAll(std::string &value, const std::string &token, const std::string &replacement) {
    for (size_t position = 0; (position = value.find(token, position)) != std::string::npos;) {
        value.replace(position, token.size(), replacement);
        position += replacement.size();
    }
}

std::string utf8(uint32_t codePoint) {
    std::string result;
    if (codePoint <= 0x7F) {
        result.push_back(static_cast<char>(codePoint));
    } else if (codePoint <= 0x7FF) {
        result.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint <= 0xFFFF) {
        result.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        result.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        result.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        result.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        result.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
    return result;
}

struct GlyphRangeLoad {
    std::string fontStack;
    uint32_t range;
    uint32_t start;
    uint32_t end;
    std::string url;
};
}

FontProviderManager::FontProviderManager(
        const std::shared_ptr<FontLoaderInterface> &fontLoader,
        std::optional<std::string> glyphsUrl,
        std::vector<std::shared_ptr<LoaderInterface>> loaders,
        std::shared_ptr<GraphicsObjectFactoryInterface> graphicsFactory)
    : fontLoader(fontLoader), glyphsUrl(std::move(glyphsUrl)), loaders(std::move(loaders)),
      graphicsFactory(std::move(graphicsFactory)) {}

bool FontProviderManager::hasGlyphRanges(const std::vector<FontRequest> &requests) {
    if (!glyphsUrl) return true;
    std::lock_guard lock(glyphCacheMutex);
    for (const auto &[fontNames, text] : requests) {
        const auto stack = join(fontNames, ",");
        for (const auto &[character, codePoint] : TextHelper::splitUtf8(text))
            if (!glyphRangeCache.count({stack, codePoint / glyphsPerRange})) return false;
    }
    return true;
}

::djinni::Future<void> FontProviderManager::preloadFonts(
        const std::vector<FontRequest> &requests) {
    if (!glyphsUrl) return ::djinni::Promise<void>::resolve(true);

    std::set<std::pair<std::string, uint32_t>> requestedRanges;
    for (const auto &[fontNames, text] : requests) {
        if (fontNames.empty()) continue;
        const auto fontStack = join(fontNames, ",");
        for (const auto &[character, codePoint] : TextHelper::splitUtf8(text)) {
            requestedRanges.emplace(fontStack, codePoint / glyphsPerRange);
        }
    }

    struct Context {
        explicit Context(size_t count) : remaining(count) {}
        std::atomic<size_t> remaining;
        ::djinni::Promise<void> promise;
    };

    std::vector<std::pair<GlyphRangeLoad, std::shared_ptr<GlyphRangeRequest>>> loads;
    std::shared_ptr<Context> context;
    {
        std::lock_guard lock(glyphCacheMutex);
        std::vector<std::shared_ptr<GlyphRangeRequest>> pending;
        for (const auto &[fontStack, range] : requestedRanges) {
            const auto key = std::make_pair(fontStack, range);
            if (glyphRangeCache.count(key)) continue;

            auto [inFlight, inserted] = inFlightGlyphRanges.try_emplace(key, std::make_shared<GlyphRangeRequest>());
            pending.push_back(inFlight->second);
            if (!inserted) continue;

            const uint32_t start = range * glyphsPerRange;
            const uint32_t end = start + glyphsPerRange - 1;
            auto url = *glyphsUrl;
            replaceAll(url, "{fontstack}", encodePathSegment(fontStack));
            replaceAll(url, "{range}", std::to_string(start) + "-" + std::to_string(end));
            loads.push_back({{fontStack, range, start, end, std::move(url)}, inFlight->second});
        }

        if (pending.empty()) return ::djinni::Promise<void>::resolve(true);
        context = std::make_shared<Context>(pending.size());
        for (const auto &request : pending) {
            request->waiters.emplace_back([context]() {
                if (--context->remaining == 0) context->promise.setValue();
            });
        }
    }

    auto future = context->promise.getFuture();
    std::weak_ptr<FontProviderManager> weakSelf = shared_from_this();

    for (const auto &item : loads) {
        const auto load = item.first;
        const auto request = item.second;
        LoaderHelper::loadDataAsync(load.url, std::nullopt, loaders).then(
            [weakSelf, request, load](::djinni::Future<::DataLoaderResult> result) {
                bool loaded = false;
                try {
                    const auto response = result.get();
                    if (response.status == LoaderStatus::OK && response.data) {
                        auto glyphs = GlyphPbfParser::parse(response.data->buf(), response.data->len(), load.start, load.end);
                        if (auto self = weakSelf.lock()) {
                            std::lock_guard lock(self->glyphCacheMutex);
                            self->glyphRangeCache.emplace(
                                std::make_pair(load.fontStack, load.range),
                                std::make_shared<const std::vector<SdfGlyph>>(std::move(glyphs)));
                            loaded = true;
                        }
                    }
                } catch (const std::exception &error) {
                    LogError <<= "Unable to parse glyph range " + std::to_string(load.start) + "-" +
                                std::to_string(load.end) + ": " + error.what();
                }

                std::vector<std::function<void()>> waiters;
                if (auto self = weakSelf.lock()) {
                    std::lock_guard lock(self->glyphCacheMutex);
                    self->inFlightGlyphRanges.erase({load.fontStack, load.range});
                    waiters = std::move(request->waiters);
                } else {
                    waiters = std::move(request->waiters);
                }

                if (!loaded) {
                    LogError <<= "Unable to load glyph range " + std::to_string(load.start) + "-" +
                                std::to_string(load.end) + " from " + load.url;
                }
                for (const auto &waiter : waiters) waiter();
            });
    }
    return future;
}

std::shared_ptr<FontLoaderResult> FontProviderManager::loadFont(
        const std::vector<std::string> &fontNames, const std::string &text) {
    auto legacyResult = loadLegacyFont(fontNames);
    if (legacyResult->status == LoaderStatus::OK && legacyResult->fontData && legacyResult->imageData) {
        return legacyResult;
    }
    if (!glyphsUrl) return legacyResult;
    if (fontNames.empty()) return std::make_shared<FontLoaderResult>(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER);

    const auto fontStack = join(fontNames, ",");
    std::set<uint32_t> requestedCodePoints;
    for (const auto &[character, codePoint] : TextHelper::splitUtf8(text)) {
        requestedCodePoints.insert(codePoint);
    }

    std::set<uint32_t> codePoints;
    std::vector<std::shared_ptr<const std::vector<SdfGlyph>>> ranges;
    {
        std::unique_lock lock(glyphCacheMutex);
        std::copy_if(requestedCodePoints.begin(), requestedCodePoints.end(), std::inserter(codePoints, codePoints.end()),
                     [this, &fontStack](uint32_t codePoint) {
                         return glyphRangeCache.count({fontStack, codePoint / glyphsPerRange}) != 0;
                     });
        if (codePoints.empty()) {
            lock.unlock();
            return loadLegacyFont(fontNames);
        }
        std::set<uint32_t> requestedRanges;
        for (const auto codePoint : codePoints) requestedRanges.insert(codePoint / glyphsPerRange);
        for (const auto range : requestedRanges) ranges.push_back(glyphRangeCache.at({fontStack, range}));

        auto &atlases = sharedAtlases[fontStack];
        for (auto &atlas : atlases) {
            if (std::includes(atlas.codePoints.begin(), atlas.codePoints.end(), codePoints.begin(), codePoints.end())) {
                return loadFromAtlas(fontStack, atlas, codePoints, ranges);
            }
        }

        for (auto &atlas : atlases) {
            std::set<uint32_t> missing;
            std::set_difference(codePoints.begin(), codePoints.end(), atlas.codePoints.begin(), atlas.codePoints.end(),
                                std::inserter(missing, missing.end()));
            if (!missing.empty()) {
                auto result = loadFromAtlas(fontStack, atlas, codePoints, ranges);
                if (result->status == LoaderStatus::OK) return result;
            }
        }

        atlases.emplace_back();
        auto &atlas = atlases.back();
        auto result = loadFromAtlas(fontStack, atlas, codePoints, ranges);
        if (result->status != LoaderStatus::OK) atlases.pop_back();
        return result;
    }
}

std::shared_ptr<FontLoaderResult> FontProviderManager::loadFromAtlas(
        const std::string &fontStack, SharedAtlas &atlas, const std::set<uint32_t> &codePoints,
        const std::vector<std::shared_ptr<const std::vector<SdfGlyph>>> &ranges) {
    auto result = buildRangeAtlas(fontStack, atlas, codePoints, ranges);
    if (result->status == LoaderStatus::OK) {
        atlas.lastUsed = ++atlasUseCounter;
        evictAtlases();
    }
    return result;
}

void FontProviderManager::evictAtlases() {
    size_t count = 0;
    for (const auto &entry : sharedAtlases) count += entry.second.size();

    while (count > maxCachedAtlasPages) {
        auto oldestStack = sharedAtlases.end();
        size_t oldestIndex = 0;
        for (auto stack = sharedAtlases.begin(); stack != sharedAtlases.end(); ++stack) {
            for (size_t index = 0; index < stack->second.size(); ++index) {
                if (oldestStack == sharedAtlases.end() ||
                    stack->second[index].lastUsed < oldestStack->second[oldestIndex].lastUsed) {
                    oldestStack = stack;
                    oldestIndex = index;
                }
            }
        }
        oldestStack->second.erase(oldestStack->second.begin() + oldestIndex);
        if (oldestStack->second.empty()) sharedAtlases.erase(oldestStack);
        --count;
    }
}

std::shared_ptr<FontLoaderResult> FontProviderManager::loadLegacyFont(
        const std::vector<std::string> &fontNames) {
    if (!fontLoader) return std::make_shared<FontLoaderResult>(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER);
    for (const auto &fontName : fontNames) {
        if (const auto cached = fontLoaderResults.find(fontName); cached != fontLoaderResults.end()) {
            return cached->second;
        }
        auto result = std::make_shared<FontLoaderResult>(fontLoader->loadFont(Font(fontName)));
        if (result->status == LoaderStatus::OK && result->fontData && result->imageData) {
            fontLoaderResults.emplace(fontName, result);
            return result;
        }
    }
    return std::make_shared<FontLoaderResult>(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER);
}

std::shared_ptr<FontLoaderResult> FontProviderManager::buildRangeAtlas(
        const std::string &fontStack, SharedAtlas &atlas, const std::set<uint32_t> &codePoints,
        const std::vector<std::shared_ptr<const std::vector<SdfGlyph>>> &ranges) {
    std::map<uint32_t, const SdfGlyph *> glyphs;
    for (const auto &range : ranges) {
        for (const auto &glyph : *range) {
            if (!codePoints.count(glyph.codePoint)) continue;
            glyphs.emplace(glyph.codePoint, &glyph);
        }
    }

    std::vector<const SdfGlyph *> drawable;
    for (const auto &[codePoint, glyph] : glyphs) {
        if (!atlas.glyphs.count(codePoint) && !glyph->bitmap.empty()) drawable.push_back(glyph);
    }
    std::sort(drawable.begin(), drawable.end(), [](const auto *left, const auto *right) {
        return left->height != right->height ? left->height > right->height : left->codePoint < right->codePoint;
    });

    int32_t nextX = atlas.x;
    int32_t nextY = atlas.y;
    int32_t rowHeight = atlas.rowHeight;
    for (const auto *glyph : drawable) {
        const auto width = static_cast<int32_t>(glyph->width + 2 * sdfBorder);
        const auto height = static_cast<int32_t>(glyph->height + 2 * sdfBorder);
        if (nextX + width + 1 > sharedAtlasSize) {
            nextX = 1;
            nextY += rowHeight + 1;
            rowHeight = 0;
        }
        if (nextY + height + 1 > sharedAtlasSize) {
            LogError <<= "Shared glyph atlas is full for " + fontStack;
            return std::make_shared<FontLoaderResult>(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER);
        }
        nextX += width + 1;
        rowHeight = std::max(rowHeight, height);
    }

    if (!graphicsFactory) return std::make_shared<FontLoaderResult>(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER);
    if (!atlas.texture) {
        atlas.texture = graphicsFactory->createMutableTextureHolder(
            ::djinni::DataRef(static_cast<size_t>(sharedAtlasSize) * sharedAtlasSize * 4),
            sharedAtlasSize, sharedAtlasSize);
        if (!atlas.texture) return std::make_shared<FontLoaderResult>(nullptr, std::nullopt, LoaderStatus::ERROR_OTHER);
    }

    for (const auto *glyph : drawable) {
        const auto width = static_cast<int32_t>(glyph->width + 2 * sdfBorder);
        const auto height = static_cast<int32_t>(glyph->height + 2 * sdfBorder);
        if (atlas.x + width + 1 > sharedAtlasSize) {
            atlas.x = 1;
            atlas.y += atlas.rowHeight + 1;
            atlas.rowHeight = 0;
        }
        std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4, 0);
        for (int32_t y = 0; y < height; ++y) {
            for (int32_t x = 0; x < width; ++x) {
                const auto source = glyph->bitmap[static_cast<size_t>(y) * width + x];
                const auto normalized = static_cast<uint8_t>(source > sdfSourceEdge - 128 ? source - (sdfSourceEdge - 128) : 0);
                const auto destination = (static_cast<size_t>(y) * width + x) * 4;
                rgba[destination] = normalized;
                rgba[destination + 1] = normalized;
                rgba[destination + 2] = normalized;
                rgba[destination + 3] = 255;
            }
        }
        const auto glyphX = atlas.x;
        const auto glyphY = atlas.y;
        atlas.texture->uploadTextureRegion(::djinni::DataRef(std::move(rgba)), glyphX, glyphY, width, height);
        const double s0 = static_cast<double>(glyphX) / sharedAtlasSize;
        const double s1 = static_cast<double>(glyphX + width) / sharedAtlasSize;
        const double t0 = static_cast<double>(glyphY) / sharedAtlasSize;
        const double t1 = static_cast<double>(glyphY + height) / sharedAtlasSize;
        atlas.glyphs.emplace(glyph->codePoint, FontGlyph(
            utf8(glyph->codePoint),
            Vec2D(glyph->advance / fontSize, 0),
            Vec2D(width / fontSize, height / fontSize),
            Vec2D((glyph->left - static_cast<int32_t>(sdfBorder)) / fontSize,
                  (glyph->top + static_cast<int32_t>(sdfBorder)) / fontSize),
            Quad2dD(Vec2D(s0, t1), Vec2D(s1, t1), Vec2D(s1, t0), Vec2D(s0, t0))));
        atlas.x += width + 1;
        atlas.rowHeight = std::max(atlas.rowHeight, height);
    }
    atlas.codePoints.insert(codePoints.begin(), codePoints.end());

    std::vector<FontGlyph> fontGlyphs;
    for (const auto codePoint : codePoints) {
        const auto glyph = atlas.glyphs.find(codePoint);
        if (glyph != atlas.glyphs.end()) fontGlyphs.push_back(glyph->second);
    }
    for (const auto &[codePoint, glyph] : glyphs) {
        if (atlas.glyphs.count(codePoint)) continue;
        const auto bitmapWidth = glyph->bitmap.empty() ? 0.0 : static_cast<double>(glyph->width + 2 * sdfBorder);
        const auto bitmapHeight = glyph->bitmap.empty() ? 0.0 : static_cast<double>(glyph->height + 2 * sdfBorder);
        fontGlyphs.emplace_back(
            utf8(codePoint),
            Vec2D(glyph->advance / fontSize, 0),
            Vec2D(bitmapWidth / fontSize, bitmapHeight / fontSize),
            Vec2D((glyph->left - static_cast<int32_t>(sdfBorder)) / fontSize,
                  (glyph->top + static_cast<int32_t>(sdfBorder)) / fontSize),
            Quad2dD(Vec2D(0, 0), Vec2D(0, 0), Vec2D(0, 0), Vec2D(0, 0)));
    }
    // Bearings are ascender-relative, so the line box starts at the ascender line.
    double ascender = 0.0;
    for (const auto &range : ranges) {
        for (const auto &glyph : *range) {
            if (glyph.bitmap.empty() && glyph.top < 0) {
                ascender = -glyph.top;
                break;
            }
        }
        if (ascender != 0.0) break;
    }
    if (ascender == 0.0) ascender = defaultAscender;
    FontWrapper info(fontStack, (ascender + defaultDescender) / fontSize, ascender / fontSize,
                     Vec2D(sharedAtlasSize, sharedAtlasSize), fontSize, 8.0);
    return std::make_shared<FontLoaderResult>(atlas.texture->asTextureHolder(), FontData(std::move(info), std::move(fontGlyphs)), LoaderStatus::OK);
}
