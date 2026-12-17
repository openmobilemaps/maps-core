/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#include "GlyphPbfParser.h"

#include <protozero/pbf_reader.hpp>

std::vector<SdfGlyph> GlyphPbfParser::parse(const uint8_t *data, size_t size,
                                            uint32_t rangeStart, uint32_t rangeEnd) {
    std::vector<SdfGlyph> result;
    protozero::pbf_reader document(reinterpret_cast<const char *>(data), size);

    while (document.next(1)) {
        auto fontStack = document.get_message();
        while (fontStack.next(3)) {
            auto record = fontStack.get_message();
            SdfGlyph glyph{};
            protozero::data_view bitmap;
            bool hasId = false;
            bool hasWidth = false;
            bool hasHeight = false;
            bool hasLeft = false;
            bool hasTop = false;
            bool hasAdvance = false;

            while (record.next()) {
                switch (record.tag()) {
                    case 1: glyph.codePoint = record.get_uint32(); hasId = true; break;
                    case 2: bitmap = record.get_view(); break;
                    case 3: glyph.width = record.get_uint32(); hasWidth = true; break;
                    case 4: glyph.height = record.get_uint32(); hasHeight = true; break;
                    case 5: glyph.left = record.get_sint32(); hasLeft = true; break;
                    case 6: glyph.top = record.get_sint32(); hasTop = true; break;
                    case 7: glyph.advance = record.get_uint32(); hasAdvance = true; break;
                    default: record.skip(); break;
                }
            }

            const bool validMetrics = hasId && hasWidth && hasHeight && hasLeft && hasTop && hasAdvance &&
                                      glyph.width < 256 && glyph.height < 256 &&
                                      glyph.left >= -128 && glyph.left < 128 &&
                                      glyph.top >= -128 && glyph.top < 128 && glyph.advance < 256 &&
                                      glyph.codePoint >= rangeStart && glyph.codePoint <= rangeEnd;
            // A glyph without ink, such as the space, carries either no bitmap or a
            // border-only one, depending on the glyph server. Either way it draws nothing.
            const bool hasInk = glyph.width != 0 && glyph.height != 0;
            const size_t expectedBitmapSize =
                static_cast<size_t>(glyph.width + 2 * borderSize) * (glyph.height + 2 * borderSize);
            if (!validMetrics || (bitmap.size() != expectedBitmapSize && !(!hasInk && bitmap.empty()))) {
                continue;
            }

            if (hasInk) {
                glyph.bitmap.assign(reinterpret_cast<const uint8_t *>(bitmap.data()),
                                    reinterpret_cast<const uint8_t *>(bitmap.data()) + bitmap.size());
            }
            result.push_back(std::move(glyph));
        }
    }
    return result;
}
