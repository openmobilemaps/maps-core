/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#include "SymbolLinePlacement.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>

namespace {
std::vector<Vec2D> positions(const std::vector<Vec2D> &line, double spacing, bool lineCenter = false,
                            bool continuedLine = false) {
    std::vector<Vec2D> result;
    for (const auto &anchor : getSymbolLineAnchors(line, spacing, lineCenter, continuedLine)) {
        REQUIRE(anchor.segmentEnd > 0);
        REQUIRE(anchor.segmentEnd < line.size());
        REQUIRE(anchor.interpolation >= 0);
        REQUIRE(anchor.interpolation <= 1);
        const auto &a = line[anchor.segmentEnd - 1];
        const auto &b = line[anchor.segmentEnd];
        result.emplace_back(a.x + (b.x - a.x) * anchor.interpolation, a.y + (b.y - a.y) * anchor.interpolation);
    }
    return result;
}
} // namespace

TEST_CASE("Line symbols repeat within a single long segment", "[symbol-line-placement]") {
    const auto anchors = positions({{0, 0}, {1000, 0}}, 200);
    REQUIRE(anchors.size() == 4);
    for (size_t i = 0; i < anchors.size(); ++i) {
        CHECK(anchors[i].x == Catch::Approx((i + 1) * 200));
        CHECK(anchors[i].y == 0);
    }
}

TEST_CASE("Line symbol spacing does not depend on vertex density", "[symbol-line-placement]") {
    const auto anchors = positions({{0, 0}, {35, 0}, {230, 0}, {230, 0}, {450, 0}, {999, 0}, {1000, 0}}, 200);
    REQUIRE(anchors.size() == 4);
    for (size_t i = 0; i < anchors.size(); ++i) {
        CHECK(anchors[i].x == Catch::Approx((i + 1) * 200));
        CHECK(anchors[i].y == 0);
    }
}

TEST_CASE("Line symbol spacing follows bends and exact vertices", "[symbol-line-placement]") {
    const auto anchors = positions({{0, 0}, {200, 0}, {200, 200}, {400, 200}}, 200);
    REQUIRE(anchors.size() == 2);
    CHECK(anchors[0].x == 200);
    CHECK(anchors[0].y == 0);
    CHECK(anchors[1].x == 200);
    CHECK(anchors[1].y == 200);
}

TEST_CASE("Short lines receive exactly one midpoint", "[symbol-line-placement]") {
    const auto anchors = positions({{0, 0}, {10, 0}, {30, 0}, {80, 0}, {100, 0}}, 800);
    REQUIRE(anchors.size() == 1);
    CHECK(anchors[0].x == 50);
    CHECK(anchors[0].y == 0);
}

TEST_CASE("Line-center places a single midpoint regardless of spacing", "[symbol-line-placement]") {
    const auto anchors = positions({{0, 0}, {100, 0}, {100, 100}, {1000, 100}}, 100, true);
    REQUIRE(anchors.size() == 1);
    CHECK(anchors[0].x == Catch::Approx(450));
    CHECK(anchors[0].y == 100);
}

TEST_CASE("Empty and collapsed lines do not produce anchors", "[symbol-line-placement]") {
    CHECK(positions({}, 100).empty());
    CHECK(positions({{5, 5}}, 100).empty());
    CHECK(positions({{5, 5}, {5, 5}, {5, 5}}, 100).empty());
    CHECK(positions({{0, 0}, {std::numeric_limits<double>::infinity(), 0}}, 100).empty());
}

TEST_CASE("Invalid spacing safely falls back to one midpoint", "[symbol-line-placement]") {
    for (double spacing : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
        const auto anchors = positions({{0, 0}, {100, 0}}, spacing);
        REQUIRE(anchors.size() == 1);
        CHECK(anchors[0].x == 50);
    }
}

TEST_CASE("Disconnected line parts have independent midpoints", "[symbol-line-placement]") {
    for (double start : {0.0, 10000.0}) {
        const auto anchors = positions({{start, 0}, {start + 100, 0}}, 800, true);
        REQUIRE(anchors.size() == 1);
        CHECK(anchors[0].x == start + 50);
    }
}

TEST_CASE("Continued lines start at half spacing and do not force a midpoint", "[symbol-line-placement]") {
    const auto anchors = positions({{0, 50}, {1000, 50}}, 200, false, true);
    REQUIRE(anchors.size() == 5);
    for (size_t i = 0; i < anchors.size(); ++i) {
        CHECK(anchors[i].x == Catch::Approx(100 + i * 200));
    }
    CHECK(positions({{0, 50}, {40, 50}}, 200, false, true).empty());
    CHECK(positions({{0, 50}, {100, 50}}, 200, false, true).empty());
    const auto shortAnchors = positions({{0, 50}, {150, 50}}, 200, false, true);
    REQUIRE(shortAnchors.size() == 1);
    CHECK(shortAnchors[0].x == 100);
    const auto center = positions({{0, 50}, {40, 50}}, 200, true, true);
    REQUIRE(center.size() == 1);
    CHECK(center[0].x == 20);
}

TEST_CASE("Buffered geometry clips to tile entries in both directions", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    for (bool reversed : {false, true}) {
        std::vector<Vec2D> line = {{-20, 50}, {30, 50}, {120, 50}};
        if (reversed) std::reverse(line.begin(), line.end());
        const auto parts = clipSymbolLineToTile(line, tile);
        REQUIRE(parts.size() == 1);
        REQUIRE(parts[0].size() == 3);
        CHECK(parts[0].front().x == (reversed ? 100 : 0));
        CHECK(parts[0].back().x == (reversed ? 0 : 100));
        CHECK(symbolLineStartsAtTileEdge(parts[0], tile));
        const auto anchors = positions(parts[0], 40, false, true);
        REQUIRE(anchors.size() == 2);
        CHECK(anchors[0].x == Catch::Approx(reversed ? 80 : 20));
        CHECK(anchors[1].x == Catch::Approx(reversed ? 40 : 60));
        for (const auto &anchor : anchors) CHECK(isSymbolAnchorInTile(anchor, tile));
    }
}

TEST_CASE("Buffered clipping handles vertical and diagonal lines", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    const auto vertical = clipSymbolLineToTile({{50, -20}, {50, 120}}, tile);
    REQUIRE(vertical.size() == 1);
    CHECK(vertical[0].front() == Vec2D(50, 0));
    CHECK(vertical[0].back() == Vec2D(50, 100));
    const auto diagonal = clipSymbolLineToTile({{-20, -20}, {120, 120}}, tile);
    REQUIRE(diagonal.size() == 1);
    CHECK(diagonal[0].front() == Vec2D(0, 0));
    CHECK(diagonal[0].back() == Vec2D(100, 100));
}

TEST_CASE("Tile anchors are independent of buffer size and vertex density", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    for (const auto &line : std::vector<std::vector<Vec2D>>{
             {{0, 50}, {100, 50}}, {{-20, 50}, {120, 50}},
             {{-50, 50}, {10, 50}, {10, 50}, {35, 50}, {80, 50}, {150, 50}}}) {
        const auto parts = clipSymbolLineToTile(line, tile);
        REQUIRE(parts.size() == 1);
        const auto anchors = positions(parts[0], 40, false, symbolLineStartsAtTileEdge(parts[0], tile));
        REQUIRE(anchors.size() == 2);
        CHECK(anchors[0].x == Catch::Approx(20));
        CHECK(anchors[1].x == Catch::Approx(60));
        CHECK(positions(parts[0], 400, false, true).empty());
    }
}

TEST_CASE("Continuation accounts for float tile-grid rounding", "[symbol-line-placement]") {
    const RectD tile(-0.34, 10018754.34, 10018754, -10018754);
    const double tolerance = getSymbolTileEdgeTolerance(tile, 2, 1);
    CHECK(tolerance > 0.34);
    const auto unbuffered = clipSymbolLineToTile({{0, 4007501.66}, {6679169.44, 4007501.66}}, tile);
    const auto buffered = clipSymbolLineToTile({{-2504688, 4007501.66}, {6679169.44, 4007501.66}}, tile);
    REQUIRE(unbuffered.size() == 1);
    REQUIRE(buffered.size() == 1);
    CHECK(unbuffered[0].front().x == 0);
    CHECK(buffered[0].front().x == tile.x);
    CHECK(symbolLineStartsAtTileEdge(unbuffered[0], tile, tolerance));
    const auto unbufferedAnchors = positions(unbuffered[0], 1775086, false, true);
    const auto bufferedAnchors = positions(buffered[0], 1775086, false, true);
    REQUIRE(unbufferedAnchors.size() == bufferedAnchors.size());
    for (size_t i = 0; i < unbufferedAnchors.size(); ++i) {
        CHECK(unbufferedAnchors[i].x == Catch::Approx(bufferedAnchors[i].x).margin(tolerance));
    }
    CHECK_FALSE(symbolLineStartsAtTileEdge({{10, 4007501.66}, {100, 4007501.66}}, tile, tolerance));
}

TEST_CASE("Clipping preserves connections between large projected coordinates", "[symbol-line-placement]") {
    const RectD tile(-3000000, 10000000, 10000000, -10000000);
    const std::vector<Vec2D> line = {{-2504688, 4007501.66}, {6679169.44, 4007501.66}, {6679169.44, 5000000}};
    const auto parts = clipSymbolLineToTile(line, tile);
    REQUIRE(parts.size() == 1);
    CHECK(parts[0] == line);
}

TEST_CASE("Tile exits and reentries produce independent clipped parts", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    const auto parts = clipSymbolLineToTile({{20, 20}, {120, 20}, {120, 80}, {20, 80}}, tile);
    REQUIRE(parts.size() == 2);
    CHECK(parts[0].front() == Vec2D(20, 20));
    CHECK(parts[0].back() == Vec2D(100, 20));
    CHECK_FALSE(symbolLineStartsAtTileEdge(parts[0], tile));
    CHECK(parts[1].front() == Vec2D(100, 80));
    CHECK(parts[1].back() == Vec2D(20, 80));
    CHECK(symbolLineStartsAtTileEdge(parts[1], tile));
    CHECK(positions(parts[1], 200, false, true).empty());
}

TEST_CASE("Real endpoints retain short-line fallback after clipping", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    for (const auto &line : std::vector<std::vector<Vec2D>>{{{20, 50}, {40, 50}}, {{40, 50}, {20, 50}}}) {
        const auto parts = clipSymbolLineToTile(line, tile);
        REQUIRE(parts.size() == 1);
        CHECK_FALSE(symbolLineStartsAtTileEdge(parts[0], tile));
        const auto anchors = positions(parts[0], 200);
        REQUIRE(anchors.size() == 1);
        CHECK(anchors[0].x == 30);
    }
}

TEST_CASE("Tile ownership is half open for ascending and descending axes", "[symbol-line-placement]") {
    const RectD left(0, 100, 100, -100), right(100, 100, 100, -100);
    CHECK(isSymbolAnchorInTile({0, 100}, left));
    CHECK_FALSE(isSymbolAnchorInTile({100, 50}, left));
    CHECK(isSymbolAnchorInTile({100, 50}, right));
    CHECK_FALSE(isSymbolAnchorInTile({50, 0}, left));
    CHECK(isSymbolAnchorInTile({50, 100}, left));
    CHECK_FALSE(isSymbolAnchorInTile({-1, 50}, left));
    CHECK(isSymbolAnchorInTile({0, 0}, RectD(0, 0, 100, 100)));
    CHECK_FALSE(isSymbolAnchorInTile({50, 100}, RectD(0, 0, 100, 100)));
}

TEST_CASE("Clipping rejects outside degenerate and nonfinite geometry", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    CHECK(clipSymbolLineToTile({}, tile).empty());
    CHECK(clipSymbolLineToTile({{50, 50}}, tile).empty());
    CHECK(clipSymbolLineToTile({{50, 50}, {50, 50}}, tile).empty());
    CHECK(clipSymbolLineToTile({{-20, 50}, {-10, 50}}, tile).empty());
    CHECK(clipSymbolLineToTile({{-20, 20}, {20, -20}}, tile).empty());
    CHECK(clipSymbolLineToTile({{0, 0}, {std::numeric_limits<double>::infinity(), 50}}, tile).empty());
    CHECK(clipSymbolLineToTile({{0, 0}, {100, 100}}, RectD(0, 0, 0, 100)).empty());
    const auto duplicate = clipSymbolLineToTile({{20, 20}, {20, 20}, {80, 80}}, tile);
    REQUIRE(duplicate.size() == 1);
    REQUIRE(duplicate[0].size() == 2);
}

TEST_CASE("Float grid tolerance must not move interior lines onto an excluded edge", "[symbol-line-placement]") {
    const double width = 40075016.68557849 / (1 << 18);
    const RectD tile(0, width, width, -width);
    CHECK(getSymbolTileEdgeTolerance(tile, 143750, 93750) > 0.5);
    const std::vector<Vec2D> line = {{width - 0.5, 20}, {width - 0.5, 130}};
    const auto parts = clipSymbolLineToTile(line, tile);
    REQUIRE(parts.size() == 1);
    CHECK(parts[0] == line);
    const auto anchors = positions(parts[0], 20);
    REQUIRE(anchors.size() == 5);
    for (const auto &anchor : anchors) {
        CHECK(isSymbolAnchorInTile(anchor, tile));
    }
}

TEST_CASE("Interior lines bypass clipping without changing its output", "[symbol-line-placement]") {
    for (const auto &tile : {RectD(0, 100, 100, -100), RectD(0, 0, 100, 100)}) {
        const std::vector<Vec2D> line = {{10, 20}, {40, 60}, {90, 80}};
        CHECK_FALSE(symbolLineNeedsClipping(line, tile));
        const auto clipped = clipSymbolLineToTile(line, tile);
        REQUIRE(clipped.size() == 1);
        CHECK(clipped[0] == line);
    }
}

TEST_CASE("The clipping fast path retains boundary and invalid-geometry handling", "[symbol-line-placement]") {
    const RectD tile(0, 100, 100, -100);
    for (const auto &line : std::vector<std::vector<Vec2D>>{
             {{0, 50}, {100, 50}}, {{-20, 50}, {120, 50}},
             {{10, 50}, {120, 50}}, {{10, 50}, {10, 50}, {90, 50}},
             {{1e-13, 50}, {90, 50}}, {{10, 50}, {100 - 1e-13, 50}},
             {{10, 50}, {std::numeric_limits<double>::quiet_NaN(), 50}},
             {{10, 50}, {std::numeric_limits<double>::infinity(), 50}}}) {
        CHECK(symbolLineNeedsClipping(line, tile));
    }
    CHECK(symbolLineNeedsClipping({{10, 50}, {90, 50}}, RectD(0, 0, 0, 100)));
}
