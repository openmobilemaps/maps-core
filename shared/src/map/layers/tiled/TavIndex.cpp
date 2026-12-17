/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "TavIndex.h"

#include <cstring>

namespace {

const size_t TAV_HEADER_SIZE = 12;
const int32_t TAV_MAX_ZOOM = 30;

const uint32_t CODE_ABSENT = 0b00;
const uint32_t CODE_LEAF = 0b01;
const uint32_t CODE_MIXED = 0b10;

/// Reads big-endian bit fields and refuses to run off the end of the buffer.
class BitReader {
  public:
    BitReader(const uint8_t *data, size_t bitCount)
        : data(data)
        , bitCount(bitCount) {}

    uint32_t read(size_t bits) {
        uint32_t value = 0;
        for (size_t i = 0; i < bits; i++) {
            if (pos >= bitCount) {
                ok = false;
                return 0;
            }
            const uint8_t bit = (data[pos >> 3] >> (7 - (pos & 7))) & 1;
            value = (value << 1) | bit;
            pos++;
        }
        return value;
    }

    bool ok = true;

  private:
    const uint8_t *data;
    size_t bitCount;
    size_t pos = 0;
};

} // namespace

std::shared_ptr<TavIndex> TavIndex::parse(const uint8_t *data, size_t length) {
    if (data == nullptr || length < TAV_HEADER_SIZE || std::memcmp(data, "TAV1", 4) != 0) {
        return nullptr;
    }

    // flags and reserved carry no meaning yet. Refusing anything but zero is what lets them gain
    // one later: a reader that ignored them would answer confidently from a file it half understood.
    if (data[6] != 0 || data[7] != 0) {
        return nullptr;
    }

    auto index = std::shared_ptr<TavIndex>(new TavIndex());
    index->minZoomValue = data[4];
    index->maxZoomValue = data[5];
    if (index->maxZoomValue > TAV_MAX_ZOOM || index->minZoomValue > index->maxZoomValue) {
        return nullptr;
    }

    index->crsValue = static_cast<int32_t>(static_cast<uint32_t>(data[8]) | (static_cast<uint32_t>(data[9]) << 8) |
                                           (static_cast<uint32_t>(data[10]) << 16) | (static_cast<uint32_t>(data[11]) << 24));
    if (index->crsValue == 0) {
        return nullptr; // every file has to say which tile scheme it describes
    }

    BitReader reader(data + TAV_HEADER_SIZE, (length - TAV_HEADER_SIZE) * 8);

    // Depth-first, writing each node into a slot its parent reserved, so a node's four children
    // always end up consecutive even though their own subtrees are appended in between.
    auto &nodes = index->nodes;
    nodes.assign(1, Node::absent());
    struct Frame {
        int32_t slot;
        int32_t childrenDone;
        int32_t base;
        int32_t level;
    };
    std::vector<Frame> stack;
    stack.push_back({0, -1, -1, 0});

    while (!stack.empty()) {
        Frame &frame = stack.back();
        if (frame.childrenDone >= 0) {
            // Returning to a mixed node; queue the next child, or pop when all four are done.
            if (frame.childrenDone == 4) {
                stack.pop_back();
                continue;
            }
            const int32_t slot = frame.base + frame.childrenDone;
            const int32_t childLevel = frame.level + 1;
            frame.childrenDone++;
            stack.push_back({slot, -1, -1, childLevel});
            continue;
        }

        const uint32_t code = reader.read(2);
        if (!reader.ok) {
            return nullptr;
        }
        if (code == CODE_ABSENT) {
            nodes[frame.slot] = Node::absent();
            stack.pop_back();
            continue;
        }
        if (code == CODE_LEAF) {
            const uint32_t depth = reader.read(5);
            if (!reader.ok) {
                return nullptr;
            }
            // A leaf claims presence from its own level down to depth, so a depth above the node
            // is the only thing it can mean. Below its level would be a second way of spelling an
            // absent subtree, and past maxZoom would contradict the header. Rejecting both leaves
            // one meaning per file, and rules out ABSENT_DEPTH on the way, since maxZoom stops at
            // 30.
            if (static_cast<int32_t>(depth) < frame.level || static_cast<int32_t>(depth) > index->maxZoomValue) {
                return nullptr;
            }
            nodes[frame.slot] = Node::presentTo(depth);
            stack.pop_back();
            continue;
        }
        if (code != CODE_MIXED) {
            return nullptr; // 11 is reserved; a file using it is one we do not understand
        }

        const size_t base = nodes.size();
        if (base + 4 > MAX_NODES) {
            return nullptr; // more nodes than a child index can address
        }
        nodes.resize(base + 4, Node::absent());
        const int32_t slot = frame.slot;
        nodes[slot] = Node::withChildrenAt(static_cast<uint32_t>(base));
        // `frame` may dangle after the resize above, so reach through the stack again.
        stack.back().base = base;
        stack.back().childrenDone = 0;
    }

    return index;
}

bool TavIndex::isAvailable(int32_t x, int32_t y, int32_t zoom) {
    if (nodes.empty() || zoom < 0 || zoom > maxZoomValue) {
        return false;
    }
    if (zoom >= 32) {
        return false;
    }
    const int32_t side = 1 << zoom;
    if (x < 0 || y < 0 || x >= side || y >= side) {
        return false;
    }

    uint32_t index = 0;
    for (int32_t level = 0;; level++) {
        const Node node = nodes[index];
        if (node.firstChild == 0) {
            // A uniform subtree: present from this level down to its depth, or absent entirely.
            return node.depth != ABSENT_DEPTH && zoom <= static_cast<int32_t>(node.depth);
        }
        if (level == zoom) {
            return true; // a node with children is a tile that exists, with more below it
        }
        const int32_t shift = zoom - level - 1;
        const uint32_t child = (((y >> shift) & 1) << 1) | ((x >> shift) & 1);
        index = node.firstChild + child;
    }
}

std::shared_ptr<TavIndexInterface> TavIndexInterface::parse(const ::djinni::DataRef &data) {
    return TavIndex::parse(data.buf(), data.len());
}
