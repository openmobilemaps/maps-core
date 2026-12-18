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

#include "TavIndexInterface.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

/// A parsed TAV file: the quadtree of which tiles a source actually has.
///
/// It answers the one question tile selection asks - does this tile exist - for sources whose
/// coverage is neither a rectangle nor uniform in depth. A tile index like PMTiles can answer it
/// too, but two thirds of such an index is byte offsets and lengths, which is the part selection
/// never needs; dropping those and collapsing the uniform parts of the tree is what makes this
/// small enough to ship as a single file.
///
/// The format is specified in maps-core/docs/tav/SPEC.md; what follows is a summary.
///
/// Wire format, big-endian bit order, most significant bit of each byte first:
///
///     offset  size  field
///     0       4     magic "TAV1"
///     4       1     minZoom             u8
///     5       1     maxZoom             u8
///     6       1     flags (MUST be 0)   u8
///     7       1     reserved (MUST be 0) u8
///     8       4     crs                 i32 little endian
///     12      ...   node codes, 2 bits each, depth first from the root tile
///
/// | code | meaning                            | payload      | children |
/// |------|------------------------------------|--------------|----------|
/// | 00   | subtree entirely absent             | -            | none     |
/// | 01   | present from here down to level M   | 5-bit M      | none     |
/// | 10   | mixed: present, subtree is not      | -            | 4        |
/// | 11   | reserved                            | -            | -        |
///
/// Children follow in the order (2x, 2y), (2x+1, 2y), (2x, 2y+1), (2x+1, 2y+1).
///
/// The 5-bit depth on `01` is what keeps the file small when depth varies by region. Without it a
/// node could only collapse where coverage runs to the single global maxZoom, so every node above a
/// shallower region would stay mixed and emit four children of its own.
class TavIndex : public TavIndexInterface {
  public:
    /// Returns nullptr when the bytes are not a well-formed TAV file.
    static std::shared_ptr<TavIndex> parse(const uint8_t *data, size_t length);

    /// Does this source have a tile at this position? Coordinates are the layer's own tile
    /// coordinates, which for a TAV file means the standard web mercator pyramid.
    bool isAvailable(int32_t x, int32_t y, int32_t zoom) override;

    int32_t minZoom() override { return minZoomValue; }
    int32_t maxZoom() override { return maxZoomValue; }

    /// Which tile scheme the file describes, as a CoordinateSystemIdentifiers value. A file only
    /// answers correctly for the scheme it was built from: the same x/y/zoom mean different ground
    /// under a different one, so a consumer has to check this rather than assume.
    int32_t crs() override { return crsValue; }

    /// Number of nodes in the tree. Exposed for diagnostics and tests.
    size_t getNodeCount() const { return nodes.size(); }

  private:
    static constexpr uint32_t DEPTH_BITS = 5;
    static constexpr uint32_t CHILD_BITS = 32 - DEPTH_BITS;
    /// 31 cannot be a real depth: maxZoom is capped at 30.
    static constexpr uint32_t ABSENT_DEPTH = (1u << DEPTH_BITS) - 1;
    /// The child index has the other 27 bits, so a file may not describe more nodes than this.
    static constexpr size_t MAX_NODES = (size_t(1) << CHILD_BITS) - 1;

    /// One node in a single word. Both "nothing here" markers are values that cannot arise
    /// otherwise: a firstChild of 0 because index 0 is the root, which can never itself be a
    /// child, and a depth of ABSENT_DEPTH because maxZoom never reaches it.
    ///
    /// Bit-field layout is implementation defined, which costs nothing here: this is built in
    /// memory from the parsed file and never written out or passed across an ABI, so only its
    /// size matters. Packing it halves the array - the plain struct spent 8 bytes on 5 bytes of
    /// payload - and a lookup is bound by how much of the array fits in cache.
    struct Node {
        /// Deepest zoom present here, or ABSENT_DEPTH. Unused when the node has children, which
        /// makes it present by definition.
        uint32_t depth : DEPTH_BITS;
        /// Index of the first of four consecutive children, or 0 when there are none.
        uint32_t firstChild : CHILD_BITS;

        /// Named rather than braced, so the three kinds of node read as themselves at the call
        /// site and reordering the fields cannot quietly swap their meaning.
        static constexpr Node absent() { return {ABSENT_DEPTH, 0}; }
        static constexpr Node presentTo(uint32_t deepestZoom) { return {deepestZoom, 0}; }
        static constexpr Node withChildrenAt(uint32_t first) { return {0, first}; }
    };
    static_assert(sizeof(Node) == sizeof(uint32_t), "a node has to stay one word");

    std::vector<Node> nodes;
    int32_t minZoomValue = 0;
    int32_t maxZoomValue = 0;
    int32_t crsValue = 0;
};
