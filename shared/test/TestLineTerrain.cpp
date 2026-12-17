#include "CoordinateConversionHelper.h"
#include "CoordinateSystemFactory.h"
#include "LineHelper.h"
#include "Tiled2dMapElevationProvider.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Standalone lines follow DEM tiles and preserve altitude offsets", "[line][terrain]") {
    const auto converter = std::make_shared<CoordinateConversionHelper>(CoordinateSystemFactory::getUnitSphereSystem(), false);
    const auto geo = [](double longitude, double altitude = 25.0) { return Coord(4326, longitude, 0.0, altitude); };
    const auto tile = [](double west, double east, std::vector<float> heights) {
        std::vector<float> elevations;
        elevations.reserve(heights.size());
        for (auto height : heights) elevations.push_back(height / 6378137.0f);
        auto grid = std::make_shared<CpuElevationGrid>(std::move(elevations), static_cast<int>(heights.size()), 1);
        return ElevationTileReference{nullptr, RectCoord(Coord(4326, west, 1.0, 0.0), Coord(4326, east, -1.0, 0.0)),
                                      RectD(0, 0, 1, 1), grid};
    };
    const auto altitude = [](const Coord &coordinate) { return (coordinate.z - 1.0) * 6378137.0; };

    SECTION("Sparse segments sample a ridge between equal-height endpoints") {
        const auto ridge = tile(0, 1, {100, 900, 900, 100});
        const auto draped = LineHelper::drapePolyline({geo(0), geo(1, 75)}, {ridge}, converter);
        REQUIRE(draped.size() >= 5);
        CHECK(altitude(draped.front()) == Catch::Approx(125).margin(0.001));
        CHECK(altitude(draped[draped.size() / 2]) == Catch::Approx(950).margin(0.001));
        CHECK(altitude(draped.back()) == Catch::Approx(175).margin(0.001));
    }
    SECTION("Multiple tiles, provider precedence, missing coverage and removal") {
        const auto low = tile(0, 1, {100, 100});
        const auto high = tile(1, 2, {500, 500});
        const auto override = tile(0, 1, {300, 300});
        const std::vector<Coord> route{geo(-1), geo(.5), geo(1.5), geo(3)};
        const auto draped = LineHelper::drapePolyline(route, {override, low, high}, converter);
        CHECK(altitude(draped.front()) == Catch::Approx(25).margin(0.001));
        CHECK(altitude(draped.back()) == Catch::Approx(25).margin(0.001));
        bool sampledFirst = false, sampledSecond = false;
        for (const auto &point : draped) {
            const double longitude = point.x * 180.0 / M_PI + 180.0;
            if (longitude > .1 && longitude < .9) {
                sampledFirst = true;
                CHECK(altitude(point) == Catch::Approx(325).margin(0.001));
            }
            if (longitude > 1.1 && longitude < 1.9) {
                sampledSecond = true;
                CHECK(altitude(point) == Catch::Approx(525).margin(0.001));
            }
        }
        CHECK(sampledFirst);
        CHECK(sampledSecond);
        const auto restored = LineHelper::drapePolyline(route, {}, converter);
        REQUIRE(restored.size() == route.size());
        for (const auto &point : restored) CHECK(altitude(point) == Catch::Approx(25).margin(0.001));
    }
    SECTION("Date-line crossings use the short path and the tile on either side") {
        const auto draped = LineHelper::drapePolyline({geo(179.5), geo(-179.5)},
            {tile(179, 180, {100, 100}), tile(-180, -179, {200, 200})}, converter);
        REQUIRE(draped.size() >= 3);
        CHECK(std::abs(draped.back().x - draped.front().x) == Catch::Approx(M_PI / 180.0));
        CHECK(altitude(draped.front()) == Catch::Approx(125).margin(0.001));
        CHECK(altitude(draped.back()) == Catch::Approx(225).margin(0.001));
    }
    SECTION("Empty and single-point lines") {
        CHECK(LineHelper::drapePolyline({}, {}, converter).empty());
        const auto point = LineHelper::drapePolyline({geo(.5)}, {tile(0, 1, {100})}, converter);
        REQUIRE(point.size() == 1);
        CHECK(altitude(point.front()) == Catch::Approx(125).margin(0.001));
    }
}
