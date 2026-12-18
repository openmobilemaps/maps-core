#include "CoordinateConversionHelper.h"
#include "CoordinateConverterInterface.h"
#include "CoordinateSystemFactory.h"
#include "CoordinateSystemIdentifiers.h"
#include <cmath>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
class OffsetConverter final : public CoordinateConverterInterface {
public:
    explicit OffsetConverter(double offset) : offset(offset) {}
    int32_t getFrom() override { return 101; }
    int32_t getTo() override { return 102; }
    Coord convert(const Coord &coord) override { return Coord(getTo(), coord.x + offset, coord.y, coord.z); }
private:
    double offset;
};
}

TEST_CASE("Render conversion caches belong to their map", "[coordinates][cache]") {
    CoordinateConversionHelper mercator(CoordinateSystemFactory::getEpsg3857System(), false);
    CoordinateConversionHelper globe(CoordinateSystemFactory::getUnitSphereSystem(), false);
    const Coord input(CoordinateSystemIdentifiers::EPSG4326(), 8, 46, 0);
    for (int i = 0; i < 3; ++i) {
        CHECK(mercator.convertToRenderSystem(input).z == 0);
        const auto sphere = globe.convertToRenderSystem(input);
        CHECK(sphere.z == 1);
        CHECK(sphere.x == Catch::Approx((8.0 - 180.0) * std::acos(-1.0) / 180.0));
    }
}

TEST_CASE("Registering a converter invalidates cached conversions", "[coordinates][cache]") {
    CoordinateConversionHelper helper;
    const Coord input(101, 2, 0, 0);
    helper.registerConverter(std::make_shared<OffsetConverter>(10));
    REQUIRE(helper.convert(102, input).x == 12);
    helper.registerConverter(std::make_shared<OffsetConverter>(20));
    CHECK(helper.convert(102, input).x == 22);
}
