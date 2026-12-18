#include "LineGeometryBuilder.h"
#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>

// Isolate mesh preparation from network, DEM decoding and GPU upload. Run an
// optimized build with '[line-width-benchmark]' --benchmark-samples 30.
TEST_CASE("Terrain line mesh preparation cost", "[!benchmark][line-width-benchmark]") {
    for (int count : {256, 768}) {
        std::vector<std::tuple<std::vector<Vec3D>, int>> lines;
        for (int line = 0; line < count; ++line) {
            std::vector<Vec3D> points;
            for (int point = 0; point < 17; ++point) {
                const double angle = point * .00001;
                points.emplace_back(std::cos(angle) - 1, line * .00001 + (point % 2) * .000003, std::sin(angle));
            }
            lines.emplace_back(std::move(points), line % 4);
        }
        const auto measure = [&]<typename Vertex>(const std::string &layout) {
            const auto label = std::to_string(count) + " " + layout;
            BENCHMARK(label + " base mesh") {
                return LineGeometryBuilder::buildMesh<Vertex>(
                    lines, {1, 0, 0}, LineCapType::ROUND, LineJoinType::ROUND, true, false);
            };
            BENCHMARK(label + " base + width refinement") {
                auto mesh = LineGeometryBuilder::buildMesh<Vertex>(
                    lines, {1, 0, 0}, LineCapType::ROUND, LineJoinType::ROUND, true, false);
                LineGeometryBuilder::subdivide(mesh, {1, 0, 0}, 1);
                return mesh;
            };
        };
        measure.template operator()<SimpleLineVertex3d>("compact");
        measure.template operator()<PackedLineVertex3d>("full");
    }
}
