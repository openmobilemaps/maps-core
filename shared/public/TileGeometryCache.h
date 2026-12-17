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

#include "IndexedGeometryInterface.h"
#include "LineCapType.h"
#include "LineJoinType.h"
#include <map>
#include <set>
#include <string>
#include <memory>
#include <mutex>
#include <tuple>
#include <vector>

class VectorTileGeometryHandler;

// One cache per versioned source tile. Keys describe the actual ordered mesh inputs,
// not style-layer names or filter expressions. Paint and display zoom remain per draw.
class TileGeometryCache {
public:
    enum class Kind { Line, Polygon, PolygonPattern, PolygonExtrusion, PolygonExtrusionPattern };

    explicit TileGeometryCache(std::set<std::string> fullLineSourceLayers = {})
        : fullLineSourceLayers(std::move(fullLineSourceLayers)) {}

    bool compactLineVertices(const std::string &sourceLayer) const {
        return fullLineSourceLayers.count(sourceLayer) == 0;
    }

    struct Part {
        std::shared_ptr<VectorTileGeometryHandler> source;
        size_t part;
        int style;
        size_t begin = 0;
        size_t end = 0;
        double extrusionRadius = 0;
        double extrusionLineWidth = 0;

        bool operator<(const Part &other) const {
            return std::tie(source, part, style, begin, end, extrusionRadius, extrusionLineWidth) <
                   std::tie(other.source, other.part, other.style, other.begin, other.end, other.extrusionRadius, other.extrusionLineWidth);
        }
    };

    struct Key {
        Kind kind;
        bool is3d = false;
        double subdivision = 0;
        LineCapType cap = LineCapType::BUTT;
        LineJoinType join = LineJoinType::MITER;
        bool dotted = false;
        std::vector<Part> parts;
        int lineWidthSubdivision = 0;
        bool lineVertical = false;
        bool lineTileMask = false;

        bool operator<(const Key &other) const {
            return std::tie(kind, is3d, subdivision, cap, join, dotted, parts, lineWidthSubdivision, lineVertical, lineTileMask) <
                   std::tie(other.kind, other.is3d, other.subdivision, other.cap, other.join, other.dotted, other.parts, other.lineWidthSubdivision, other.lineVertical, other.lineTileMask);
        }
    };

    template <typename Build>
    std::shared_ptr<IndexedGeometryInterface> getOrCreate(const Key &key, Build &&build) {
        // Creation is serialized only within this tile; two layer actors must not both
        // tessellate/upload the same mesh before either has registered its resource.
        std::lock_guard lock(mutex);
        for (auto it = geometries.begin(); it != geometries.end();) {
            if (it->second.expired()) it = geometries.erase(it);
            else ++it;
        }
        auto &entry = geometries[key];
        if (auto geometry = entry.lock()) return geometry;
        std::shared_ptr<IndexedGeometryInterface> geometry = build();
        entry = geometry;
        return geometry;
    }

private:
    const std::set<std::string> fullLineSourceLayers;
    std::mutex mutex;
    std::map<Key, std::weak_ptr<IndexedGeometryInterface>> geometries;
};
