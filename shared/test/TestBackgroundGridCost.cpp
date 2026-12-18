/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BackgroundGridRange.h"
#include "LineGeometryBuilder.h"
#include "LineGroup2dInterface.h"
#include "OwnedBytesHelper.h"
#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>
#include <iostream>

namespace {

/** Captures what the grid would upload, without a graphics context. */
class CapturingLineGroup : public LineGroup2dInterface {
  public:
    std::shared_ptr<IndexedGeometryInterface> getGeometry() override { return nullptr; }
    void setGeometry(const std::shared_ptr<IndexedGeometryInterface> &) override {}
    size_t vertexCount = 0;
    size_t vertexBytes = 0;
    size_t indexCount = 0;
    size_t indexBytes = 0;

    void setLines(const ::OwnedBytes &lines, const ::OwnedBytes &indices, const ::Vec3D &origin, bool is3d) override {
        vertexCount = (size_t)lines.elementCount;
        vertexBytes = vertexCount * lines.bytesPerElement;
        indexCount = (size_t)indices.elementCount;
        indexBytes = indexCount * indices.bytesPerElement;
        // setLines transfers ownership; take it so the benchmark does not leak every iteration
        if (is3d) OwnedBytesHelper::toUniquePtr<SimpleLineVertex3d>(lines);
        else OwnedBytesHelper::toUniquePtr<SimpleLineVertex>(lines);
        if (indices.bytesPerElement == sizeof(uint16_t)) OwnedBytesHelper::toUniquePtr<uint16_t>(indices);
        else OwnedBytesHelper::toUniquePtr<uint32_t>(indices);
    }
    void setTerrainDisplacement(bool, float) override {}
    void setTerrainDraped(bool) override {}
    std::shared_ptr<GraphicsObjectInterface> asGraphicsObject() override { return nullptr; }
};

/** Mirrors BackgroundGridObject::update()'s geometry, in render space directly. */
std::vector<std::tuple<std::vector<Vec3D>, int>> buildGridLines(int64_t cells, int64_t steps) {
    std::vector<std::tuple<std::vector<Vec3D>, int>> lines;
    lines.reserve((size_t)(2 * (cells + 1)));

    for (int64_t i = 0; i <= cells; i++) {
        std::vector<Vec3D> points;
        points.reserve((size_t)steps + 1);
        for (int64_t s = 0; s <= steps; s++) {
            points.emplace_back(i / (double)cells, s / (double)steps, 0.0);
        }
        lines.emplace_back(std::move(points), (int)backgroundGridTier(i));
    }
    for (int64_t j = 0; j <= cells; j++) {
        std::vector<Vec3D> points;
        points.reserve((size_t)steps + 1);
        for (int64_t s = 0; s <= steps; s++) {
            points.emplace_back(s / (double)steps, j / (double)cells, 0.0);
        }
        lines.emplace_back(std::move(points), (int)backgroundGridTier(j));
    }
    return lines;
}

size_t report(const char *label, int64_t cells, int64_t steps, bool is3d) {
    auto lines = buildGridLines(cells, steps);
    auto sink = std::make_shared<CapturingLineGroup>();
    if (is3d) {
        LineGeometryBuilder::buildLines<SimpleLineVertex3d>(sink, lines, Vec3D(0, 0, 0), LineCapType::BUTT, LineJoinType::MITER, true, false);
    } else {
        LineGeometryBuilder::buildLines<SimpleLineVertex>(sink, lines, Vec3D(0, 0, 0), LineCapType::BUTT, LineJoinType::MITER, false, false);
    }

    size_t points = 0;
    for (const auto &[p, _] : lines) {
        points += p.size();
    }
    std::cout << "  " << label << ": " << lines.size() << " lines, " << points << " points -> " << sink->vertexCount << " vertices, "
              << sink->indexCount / 3 << " triangles, "
              << (sink->vertexBytes + sink->indexBytes) / 1024 << " KiB uploaded\n";
    return sink->vertexCount;
}

// the per-axis cell cap, and what the snapping can add to it
constexpr int64_t CELLS = BACKGROUND_GRID_MAX_CELLS_PER_AXIS;
constexpr int64_t CELLS_SNAPPED = CELLS + 2 * (BACKGROUND_GRID_REBUILD_STEP - 1);
} // namespace

TEST_CASE("BackgroundGrid: geometry cost", "[backgroundgrid][!benchmark]") {
    std::cout << "background grid geometry:\n";
    report("2d, any zoom          ", CELLS, 1, false);
    report("3d, world view        ", CELLS, CELLS * 4, true);
    report("3d, zoomed in (before)", CELLS, CELLS * 4, true);
    report("3d, zoomed in (after) ", CELLS_SNAPPED, CELLS_SNAPPED, true);

    BENCHMARK("2d rebuild") {
        auto lines = buildGridLines(CELLS, 1);
        auto sink = std::make_shared<CapturingLineGroup>();
        LineGeometryBuilder::buildLines<SimpleLineVertex>(sink, lines, Vec3D(0, 0, 0), LineCapType::BUTT, LineJoinType::MITER, false, false);
        return sink->vertexCount;
    };

    BENCHMARK("3d rebuild, world view (4 segments per cell)") {
        auto lines = buildGridLines(CELLS, CELLS * 4);
        auto sink = std::make_shared<CapturingLineGroup>();
        LineGeometryBuilder::buildLines<SimpleLineVertex3d>(sink, lines, Vec3D(0, 0, 0), LineCapType::BUTT, LineJoinType::MITER, true, false);
        return sink->vertexCount;
    };

    BENCHMARK("3d rebuild, zoomed in (1 segment per cell, snapped range)") {
        auto lines = buildGridLines(CELLS_SNAPPED, CELLS_SNAPPED);
        auto sink = std::make_shared<CapturingLineGroup>();
        LineGeometryBuilder::buildLines<SimpleLineVertex3d>(sink, lines, Vec3D(0, 0, 0), LineCapType::BUTT, LineJoinType::MITER, true, false);
        return sink->vertexCount;
    };

    BENCHMARK("range + tier computation (runs every frame)") {
        const BackgroundGridWorld world{-20037508.34, -20037508.34, 20037508.34, 40075016.68};
        const BackgroundGridBox visible{-1e6, 1e6, -1e6, 1e6};
        return computeBackgroundGridRange(world, visible, 5e5, false).level;
    };
}
