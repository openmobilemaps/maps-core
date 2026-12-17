/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

struct SdfGlyph {
    uint32_t codePoint;
    std::vector<uint8_t> bitmap;
    uint32_t width;
    uint32_t height;
    int32_t left;
    int32_t top;
    uint32_t advance;
};

class GlyphPbfParser {
public:
    static constexpr uint32_t borderSize = 3;

    static std::vector<SdfGlyph> parse(const uint8_t *data, size_t size,
                                       uint32_t rangeStart, uint32_t rangeEnd);
};
