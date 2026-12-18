#include "PolygonExtrusionGeometry.h"
#include "earcut.hpp"
#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <cmath>
#include <string>

// Synthetic convex/concave footprints isolate mesh construction from tile IO and GPU upload.
// Run an optimized build with tests '[extrusion-benchmark]' --benchmark-samples 30.
TEST_CASE("Extrusion mesh construction cost", "[!benchmark][extrusion-benchmark]") {
    for (int count : {4, 128, 1024}) {
        std::vector<Vec2D> coordinates;
        std::vector<std::vector<std::array<double, 2>>> rings(1);
        for (int i = 0; i < count; ++i) {
            const double angle = i * 2 * M_PI / count;
            const double radius = i % 2 ? 45 : 50;
            coordinates.emplace_back(radius * std::cos(angle), radius * std::sin(angle));
            rings[0].push_back({coordinates.back().x, coordinates.back().y});
        }
        const auto triangles = mapbox::earcut<uint16_t>(rings);
        for (int mode = 0; mode < 4; ++mode) {
            const char *names[] = {"sharp", "rounded", "walls", "subdivided"};
            const auto name = std::to_string(count) + " points " + names[mode];
            BENCHMARK(std::string(name)) {
                return PolygonExtrusionGeometry::build(coordinates, triangles, RectD(-60, -60, 120, 120),
                    mode == 1 ? 1 : 0, mode == 3 ? 5 : std::numeric_limits<double>::infinity(), mode == 2 ? 2 : 0);
            };
        }
    }
}
