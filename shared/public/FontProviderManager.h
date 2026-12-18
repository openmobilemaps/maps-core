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

#include "Actor.h"
#include "FontProvider.h"
#include "FontLoaderResult.h"
#include "FontLoaderInterface.h"
#include "LoaderInterface.h"
#include "GlyphPbfParser.h"
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

class GraphicsObjectFactoryInterface;
class MutableTextureHolderInterface;

class FontProviderManager final : public ActorObject,
                                                         public FontProvider,
                                                         public std::enable_shared_from_this<FontProviderManager> {
public:
    FontProviderManager(
        const std::shared_ptr<FontLoaderInterface> &fontLoader,
        std::optional<std::string> glyphsUrl,
        std::vector<std::shared_ptr<LoaderInterface>> loaders,
        std::shared_ptr<GraphicsObjectFactoryInterface> graphicsFactory);

    bool hasGlyphRanges(const std::vector<FontRequest> &requests);

    ::djinni::Future<void> preloadFonts(const std::vector<FontRequest> &requests) override;

    std::shared_ptr<FontLoaderResult> loadFont(const std::vector<std::string> &fontNames,
                                               const std::string &text) override;

private:
    struct GlyphRangeRequest {
        std::vector<std::function<void()>> waiters;
    };

    struct SharedAtlas {
        std::set<uint32_t> codePoints;
        std::map<uint32_t, FontGlyph> glyphs;
        std::shared_ptr<MutableTextureHolderInterface> texture;
        uint64_t lastUsed = 0;
        int32_t x = 1;
        int32_t y = 1;
        int32_t rowHeight = 0;
    };

    std::shared_ptr<FontLoaderResult> loadLegacyFont(const std::vector<std::string> &fontNames);
    std::shared_ptr<FontLoaderResult> buildRangeAtlas(const std::string &fontStack,
                                                      SharedAtlas &atlas,
                                                      const std::set<uint32_t> &codePoints,
                                                      const std::vector<std::shared_ptr<const std::vector<SdfGlyph>>> &ranges);
    std::shared_ptr<FontLoaderResult> loadFromAtlas(const std::string &fontStack,
                                                   SharedAtlas &atlas,
                                                   const std::set<uint32_t> &codePoints,
                                                   const std::vector<std::shared_ptr<const std::vector<SdfGlyph>>> &ranges);
    void evictAtlases();

    std::shared_ptr<FontLoaderInterface> fontLoader;
    std::optional<std::string> glyphsUrl;
    std::vector<std::shared_ptr<LoaderInterface>> loaders;
    std::shared_ptr<GraphicsObjectFactoryInterface> graphicsFactory;
    std::unordered_map<std::string, std::shared_ptr<FontLoaderResult>> fontLoaderResults;
    std::unordered_map<std::string, std::vector<SharedAtlas>> sharedAtlases;
    uint64_t atlasUseCounter = 0;
    std::map<std::pair<std::string, uint32_t>, std::shared_ptr<const std::vector<SdfGlyph>>> glyphRangeCache;
    std::map<std::pair<std::string, uint32_t>, std::shared_ptr<GlyphRangeRequest>> inFlightGlyphRanges;
    std::mutex glyphCacheMutex;
};
