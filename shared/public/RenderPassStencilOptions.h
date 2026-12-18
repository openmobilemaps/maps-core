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

#include <cstdint>
#include <memory>

namespace StencilBits {
constexpr uint8_t none = 0;
constexpr uint8_t vectorClip = 0b1000'0000;
constexpr uint8_t tileBoundary = 0b0100'0000;
constexpr uint8_t geometryMask = vectorClip;
// Coverage scopes share the low six bits. The upper bits are reserved for clips.
constexpr uint8_t layerCoverage = 0b0011'1111;
constexpr uint8_t selfMask = 0b0111'1111;
constexpr uint8_t all = 0b1111'1111;
}

struct StencilClearOptions {
    uint8_t clearMask = StencilBits::none;

    bool isEnabled() const {
        return clearMask != StencilBits::none;
    }

    bool operator==(const StencilClearOptions &other) const {
        return clearMask == other.clearMask;
    }
};

struct StencilWriteOptions {
    uint8_t writeMask = StencilBits::none;
    uint8_t reference = StencilBits::none;

    bool isEnabled() const {
        return writeMask != StencilBits::none;
    }

    bool operator==(const StencilWriteOptions &other) const {
        return writeMask == other.writeMask &&
               reference == other.reference;
    }
};

struct StencilReadOptions {
    uint8_t readMask = StencilBits::none;
    uint8_t reference = StencilBits::none;

    bool isEnabled() const {
        return readMask != StencilBits::none;
    }

    bool operator==(const StencilReadOptions &other) const {
        return readMask == other.readMask &&
               reference == other.reference;
    }
};

struct RenderPassCoverage {};

struct RenderPassStencilOptions {
    StencilClearOptions clearBefore;
    StencilWriteOptions write;
    StencilReadOptions read;
    StencilClearOptions clearAfter;
    // Passes sharing this scope retain coverage across tile-mask changes.
    std::shared_ptr<const RenderPassCoverage> coverage;
    bool rasterClip = false; // Use the pass mask object as a tile boundary alongside the shared vector mask.

    bool isEnabled() const {
        return clearBefore.isEnabled() ||
               write.isEnabled() ||
               read.isEnabled() ||
               clearAfter.isEnabled();
    }

    struct ResolvedMasks {
        uint8_t maskObjectBit;
        uint8_t clearBeforeMask;
        uint8_t clearAfterMask;
        bool usesStencil;
    };

    ResolvedMasks resolveMasks(bool hasMaskObject, bool selfMasked) const {
        const bool legacyMask = hasMaskObject && !rasterClip && !isEnabled();
        const bool tileMask = hasMaskObject && rasterClip;
        const uint8_t maskObjectBit = tileMask ? StencilBits::tileBoundary :
                                      legacyMask ? StencilBits::geometryMask : StencilBits::none;
        const bool usesStencil = maskObjectBit != StencilBits::none || selfMasked ||
                                 read.isEnabled() || write.isEnabled() || coverage;
        const uint8_t legacyClearMask = legacyMask || selfMasked
            ? (coverage ? StencilBits::geometryMask : StencilBits::all)
            : StencilBits::none;
        return {maskObjectBit,
                usesStencil ? static_cast<uint8_t>(clearBefore.clearMask | legacyClearMask) : StencilBits::none,
                usesStencil ? static_cast<uint8_t>(clearAfter.clearMask | legacyClearMask) : StencilBits::none,
                usesStencil};
    }

    bool operator==(const RenderPassStencilOptions &other) const {
        return rasterClip == other.rasterClip &&
               clearBefore == other.clearBefore &&
               write == other.write &&
               read == other.read &&
               clearAfter == other.clearAfter &&
               coverage == other.coverage;
    }

    bool operator!=(const RenderPassStencilOptions &other) const {
        return !(*this == other);
    }
};
