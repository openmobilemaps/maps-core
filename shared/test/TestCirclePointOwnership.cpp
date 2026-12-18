/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "CirclePointOwnership.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "CoordinateSystemIdentifiers.h"
#include "geojsonvt/simplify.hpp"
#include "geojsonvt/tile.hpp"
#include "VectorTileGeometryHandler.h"
#include <catch2/catch_test_macros.hpp>

namespace {
Tiled2dMapTileInfo tile(int x, int y, int zoom = 1) {
    Epsg3857Tiled2dMapLayerConfig config("geojson", "", std::nullopt,
        Tiled2dMapVectorLayerConfig::defaultMapZoomInfo(), {zoom});
    const auto level = config.getZoomLevelInfos().front();
    // Match Tiled2dMapSource's bounds, including its float tile-width rounding.
    const double width = level.tileWidthLayerSystemUnits;
    const double left = level.bounds.topLeft.x + x * width;
    const double top = level.bounds.topLeft.y - y * width;
    return {RectCoord(Coord(3857, left, top, 0), Coord(3857, left + width, top - width, 0)),
            x, y, 0, zoom, zoom};
}
}

TEST_CASE("MVT circle points survive without an adjacent owner tile", "[circle-ownership]") {
    const auto current = tile(0, 0);
    VectorTileGeometryHandler geometry(current.bounds, 4096, std::nullopt, nullptr);
    geometry.points_begin(5);
    // Right edge, bottom edge, their intersection, and buffer-only points.
    geometry.points_point({4096, 2048});
    geometry.points_point({2048, 4096});
    geometry.points_point({4096, 4096});
    geometry.points_point({4160, 2048});
    geometry.points_point({-64, 2048});
    geometry.points_end();
    REQUIRE_FALSE(geometry.isGeoJson());
    for (const auto &point : geometry.getPointCoordinates().front()) {
        CHECK(ownsCirclePoint(point, current, geometry.isGeoJson()));
    }
}

TEST_CASE("GeoJSON circle centers have exactly one owner across tile seams", "[circle-ownership]") {
    auto feature = std::make_shared<FeatureContext>();
    feature->geomType = vtzero::GeomType::POINT;
    auto source = std::make_shared<GeoJsonGeometry>(feature,
        std::vector<std::vector<Coord>>{{Coord(3857, 0, 0, 0)}},
        std::vector<std::vector<std::vector<Coord>>>{});
    int owners = 0;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const auto current = tile(x, y);
            VectorTileGeometryHandler geometry(source, current.bounds, nullptr);
            REQUIRE(geometry.isGeoJson());
            owners += ownsCirclePoint(geometry.getPointCoordinates().front().front(), current, geometry.isGeoJson());
        }
    }
    CHECK(owners == 1);
}

TEST_CASE("GeoJSON circle centers include terminal world edges with production bounds", "[circle-ownership]") {
    for (int zoom : {0, 1, 8, 20}) {
        CAPTURE(zoom);
        const int lastIndex = (1 << zoom) - 1;
        const auto last = tile(lastIndex, lastIndex, zoom);
        auto feature = std::make_shared<FeatureContext>();
        feature->geomType = vtzero::GeomType::POINT;
        auto normalized = std::make_shared<GeoJsonGeometry>(feature,
            std::vector<std::vector<Coord>>{{Coord(3857, 1, 1, 1)}},
            std::vector<std::vector<std::vector<Coord>>>{});
        InternalTile geoJsonTile({normalized}, zoom, lastIndex, lastIndex, 4096, 0);
        const auto edge = geoJsonTile.computeTile().getFeatures().front()->coordinates.front().front();
        CHECK(ownsCirclePoint(Vec2D(edge.x, edge.y), last, true));
        CHECK(ownsCirclePoint(Vec2D(edge.x, last.bounds.topLeft.y - 1), last, true));
        CHECK(ownsCirclePoint(Vec2D(last.bounds.topLeft.x + 1, edge.y), last, true));
        CHECK_FALSE(ownsCirclePoint(Vec2D(edge.x + 1, edge.y), last, true));
        CHECK_FALSE(ownsCirclePoint(Vec2D(edge.x, edge.y - 1), last, true));
    }
    // At zoom zero, the sole tile owns all four canonical corners.
    const auto world = tile(0, 0, 0);
    for (double x : {-20037508.34, 20037508.34}) {
        for (double y : {-20037508.34, 20037508.34}) {
            CHECK(ownsCirclePoint(Vec2D(x, y), world, true));
        }
    }
}
