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

#include "RectCoord.h"
#include <string>
#include <tuple>

struct Tiled2dMapTileInfo {
    RectCoord bounds;
    int x;
    int y;
    int t;
    int zoomIdentifier;
    int zoomLevel;
    int tessellationFactor = 0;
    double precisionMetric = 1.0;

    Tiled2dMapTileInfo(RectCoord bounds, int x, int y, int z, int zoomIdentifier, int zoomLevel)
        : bounds(bounds)
        , x(x)
        , y(y)
        , t(z)
        , zoomIdentifier(zoomIdentifier)
        , zoomLevel(zoomLevel) {}

    auto keyTupleWithoutT() const {
        return std::tuple { x, y, zoomIdentifier };
    }

    constexpr auto operator<=>(const Tiled2dMapTileInfo &o) const noexcept {
        return std::tie(zoomIdentifier, x, y, t) <=> std::tie(o.zoomIdentifier, o.x, o.y, o.t);
    }
    
    constexpr bool operator==(const Tiled2dMapTileInfo &o) const noexcept {
        return (*this <=> o) == 0;
    }

    std::string to_string() const {
        return "Tiled2dMapTileInfo(" + std::to_string(zoomIdentifier) + "/" + std::to_string(x)  + "/" + std::to_string(y) + "/" + std::to_string(t) + ")";
    }

    std::string to_string_short() const {
        return std::to_string(zoomIdentifier) + "/" + std::to_string(x)  + "/" + std::to_string(y) + "/" + std::to_string(t);
    }
};

inline std::ostream& operator<<(std::ostream& os, const Tiled2dMapTileInfo& tile)
{
    return os << tile.to_string();
}

namespace std {
template <> struct hash<Tiled2dMapTileInfo> {
    inline size_t operator()(const Tiled2dMapTileInfo &k) const {
        size_t res = 17;
        res = res * 31 + std::hash<int>()( k.x );
        res = res * 31 + std::hash<int>()( k.y );
        res = res * 31 + std::hash<int>()( k.t );
        res = res * 31 + std::hash<int>()( k.zoomIdentifier );
        return res;
    }
};
} // namespace std
