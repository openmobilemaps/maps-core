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

#include "json.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

struct SpriteDesc {
    int x;
    int y;
    int width;
    int height;
    float pixelRatio;

    std::optional<std::array<float, 4>> content;
    std::vector<std::pair<float, float>> stretchX;
    std::vector<std::pair<float, float>> stretchY;
    bool hasGutter = false;

    /**
     * Packs the pattern's physical repeat size into the legacy shader format.
     *
     * Sprite dimensions are pixels in the selected atlas, while fill patterns
     * are specified in logical pixels. Convert through the sprite's pixelRatio
     * and then to framebuffer pixels using the current screen density.
     */
    float getPackedPatternSize(float screenDensityFactor) const {
        const auto ratio = pixelRatio > 0.0f ? pixelRatio : 1.0f;
        const auto density = screenDensityFactor > 0.0f ? screenDensityFactor : 1.0f;
        const auto physicalWidth = static_cast<uint32_t>(
            std::clamp(std::lround(width * density / ratio), 1l, 65535l));
        const auto physicalHeight = static_cast<uint32_t>(
            std::clamp(std::lround(height * density / ratio), 1l, 65535l));
        return static_cast<float>(physicalWidth | (physicalHeight << 16));
    }
};

inline void to_json(nlohmann::json &j, const SpriteDesc &spriteDesc) {}

inline void from_json(const nlohmann::json &j, SpriteDesc &spriteDesc) {
    j.at("x").get_to(spriteDesc.x);
    j.at("y").get_to(spriteDesc.y);
    j.at("width").get_to(spriteDesc.width);
    j.at("height").get_to(spriteDesc.height);
    j.at("pixelRatio").get_to(spriteDesc.pixelRatio);

    if (j.contains("content")) {
        spriteDesc.content = j.at("content").get<std::array<float, 4>>();
    }

    if (j.contains("stretchX")) {
        j.at("stretchX").get_to(spriteDesc.stretchX);
    }

    if (j.contains("stretchY")) {
        j.at("stretchY").get_to(spriteDesc.stretchY);
    }
}

struct SpriteData {
    std::string identifier;
    std::unordered_map<std::string, SpriteDesc> sprites;

    // Limit the change to 5% of the original icon size, independently of the chosen atlas.
    static double snappedIconDensity(double density) {
        const auto nominal = std::clamp(std::round(density), 1.0, 3.0);
        return std::abs(nominal - density) <= 0.05 * density ? nominal : density;
    }

    // Perspective can magnify a sprite far beyond its nominal display size.
    // A higher-resolution atlas changes texel density, not the logical repeat size.
    static int preferredAtlasScale(float screenDensityPpi, bool use3xSprites, bool preferHighestResolution) {
        if (use3xSprites && (preferHighestResolution || screenDensityPpi > 326.0f)) {
            return 3;
        }
        return screenDensityPpi >= 264.0f ? 2 : 1;
    }

    SpriteData(std::string identifier, std::unordered_map<std::string, SpriteDesc> sprites)
        : identifier(std::move(identifier))
        , sprites(std::move(sprites)) {
        // A sprite has a usable 1px gutter if it is inset from the top/left edges and its
        // 1px-expanded rectangle does not overlap any other sprite in the sheet.
        for (auto &[key, a] : this->sprites) {
            if (a.width <= 0 || a.height <= 0 || a.x < 1 || a.y < 1) {
                a.hasGutter = false;
                continue;
            }
            bool clear = true;
            const int aLeft = a.x - 1;
            const int aTop = a.y - 1;
            const int aRight = a.x + a.width + 1;
            const int aBottom = a.y + a.height + 1;
            for (const auto &[otherKey, b] : this->sprites) {
                if (&a == &b) {
                    continue;
                }
                if (aLeft < b.x + b.width && aRight > b.x && aTop < b.y + b.height && aBottom > b.y) {
                    clear = false;
                    break;
                }
            }
            a.hasGutter = clear;
        }
    }
};
