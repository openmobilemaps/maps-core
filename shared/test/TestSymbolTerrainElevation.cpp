/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */

#include "CoordinateConversionHelper.h"
#include "CoordinateSystemFactory.h"
#include "CoordinateSystemIdentifiers.h"
#include "SymbolLineGeometryCache.h"
#include "TerrainElevationAccess.h"
#include "Tiled2dMapElevationProvider.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
constexpr double earthRadiusMeters = 6378137.0;

class CpuOnlyTexture final : public TextureHolderInterface {
public:
    int attachAttempts = 0;
    int pixelReadAttempts = 0;

    int32_t getImageWidth() override { return 1; }
    int32_t getImageHeight() override { return 1; }
    int32_t getTextureWidth() override { return 1; }
    int32_t getTextureHeight() override { return 1; }
    int32_t attachToGraphics() override {
        ++attachAttempts;
        throw std::runtime_error("CPU terrain sampling must not attach a texture");
    }
    void clearFromGraphics() override {}
    djinni::DataRef getTextureRgbaBytes() override {
        ++pixelReadAttempts;
        throw std::runtime_error("CPU terrain sampling must not read texture pixels");
    }
    djinni::DataRef getRetainedTextureRgbaBytes() override {
        ++pixelReadAttempts;
        throw std::runtime_error("CPU terrain sampling must not retain texture pixels");
    }
};

std::shared_ptr<CpuElevationGrid> heightGrid(double metres) {
    return std::make_shared<CpuElevationGrid>(
        std::vector<float>{static_cast<float>(metres / earthRadiusMeters)}, 1, 1);
}

Tiled2dMapRasterTileInfo demTile(double west, double east, int zoom, int x,
                                  const std::shared_ptr<CpuElevationGrid> &grid,
                                  const std::shared_ptr<CpuOnlyTexture> &texture) {
    const RectCoord bounds(Coord(4326, west, 1, 0), Coord(4326, east, -1, 0));
    const Tiled2dMapTileInfo tile(bounds, x, 0, 0, zoom, zoom);
    return Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(tile, 1), texture, {},
                                    TileState::VISIBLE, 1, nullptr, grid);
}

class FixedHeights final : public TerrainElevationReader {
public:
    explicit FixedHeights(std::vector<double> heights) : heights(std::move(heights)) {}
    std::vector<double> sample(const std::vector<Coord> &coordinates) const override {
        ++samples;
        lastCoordinates = coordinates;
        return heights;
    }
    const std::vector<double> heights;
    mutable int samples = 0;
    mutable std::vector<Coord> lastCoordinates;
};

double radius(const Vec3D &point) {
    return std::sqrt(point.x * point.x + point.y * point.y + point.z * point.z);
}
} // namespace

TEST_CASE("Symbol terrain samples sibling DEM tiles despite larger vector tile bounds", "[symbol][terrain]") {
    const auto provider = std::make_shared<Tiled2dMapElevationProvider>(
        CoordinateConversionHelperInterface::independentInstance(), 1.0, RasterDemEncoding::TERRARIUM);
    const auto reader = makeTerrainElevationReader({provider});
    const auto texture = std::make_shared<CpuOnlyTexture>();
    const RectCoord vectorBounds(Coord(4326, 0, 1, 0), Coord(4326, 2, -1, 0));
    const std::vector<Coord> anchors{Coord(4326, .25, 0, 0), Coord(4326, 1.75, 0, 0),
                                     Coord(4326, 3, 0, 0)};

    VectorSet<Tiled2dMapRasterTileInfo> siblings;
    siblings.insert(demTile(0, 1, 1, 0, heightGrid(400), texture));
    siblings.insert(demTile(1, 2, 1, 1, heightGrid(1200), texture));
    provider->onTilesUpdated(siblings);

    // The former single-grid lookup cannot cover the whole vector tile.
    CHECK_FALSE(provider->getElevationFor(vectorBounds));
    const auto heights = reader->sample(anchors);
    REQUIRE(heights.size() == 3);
    CHECK(heights[0] == Catch::Approx(400).margin(.1));
    CHECK(heights[1] == Catch::Approx(1200).margin(.1));
    CHECK(std::isnan(heights[2]));
    CHECK(texture->attachAttempts == 0);
    CHECK(texture->pixelReadAttempts == 0);

    provider->onTilesUpdated({});
    const auto evicted = reader->sample(anchors);
    CHECK(std::isnan(evicted[0]));
    CHECK(std::isnan(evicted[1]));
}

TEST_CASE("Symbol terrain distinguishes sea level from unreadable DEM and falls back to a parent", "[symbol][terrain]") {
    const auto provider = std::make_shared<Tiled2dMapElevationProvider>(
        CoordinateConversionHelperInterface::independentInstance(), 1.0, RasterDemEncoding::TERRARIUM);
    const auto reader = makeTerrainElevationReader({provider});
    const auto texture = std::make_shared<CpuOnlyTexture>();
    const Coord point(4326, 1.5, 0, 0);
    const auto invalidGrid = std::make_shared<CpuElevationGrid>();
    const auto invalidFine = demTile(1, 2, 1, 1, invalidGrid, texture);

    provider->onTilesUpdated({invalidFine});
    CHECK(std::isnan(reader->sample({point})[0]));

    const auto parent = demTile(0, 2, 0, 0, heightGrid(700), texture);
    provider->onTilesUpdated({parent, invalidFine});
    CHECK(reader->sample({point})[0] == Catch::Approx(700).margin(.1));

    const auto zeroFine = demTile(1, 2, 1, 1, heightGrid(0), texture);
    provider->onTilesUpdated({parent, zeroFine});
    CHECK(reader->sample({point})[0] == Catch::Approx(0).margin(.001));
    CHECK(texture->attachAttempts == 0);
    CHECK(texture->pixelReadAttempts == 0);
}

TEST_CASE("Line labels use known terrain vertices and recover when DEM data arrives", "[symbol][terrain]") {
    const auto converter = std::make_shared<CoordinateConversionHelper>(
        CoordinateSystemFactory::getUnitSphereSystem(), false);
    const auto line = SymbolLineGeometryCache::create(converter,
        {Vec2D(0, 0), Vec2D(1, 0), Vec2D(2, 0), Vec2D(3, 0)}, 4326, true);
    REQUIRE(line);
    REQUIRE(line->cartesianVertices().size() == 4);

    const double unknown = std::numeric_limits<double>::quiet_NaN();
    const auto partial = std::make_shared<FixedHeights>(std::vector<double>{100, 200, unknown, 400});
    line->setTerrainElevationReader(partial);
    REQUIRE(partial->samples == 1);
    REQUIRE(partial->lastCoordinates.size() == 4);
    CHECK(partial->lastCoordinates[0].systemIdentifier == CoordinateSystemIdentifiers::UnitSphere());
    CHECK(line->hasTerrainElevation(0, 0, false));  // first segment has both endpoints
    CHECK_FALSE(line->hasTerrainElevation(1, 1, false));
    CHECK_FALSE(line->hasTerrainElevation(0, 0, true)); // first reversed segment crosses missing vertex
    CHECK(line->hasTerrainElevation(2, 2, true));      // final reversed segment is known
    CHECK(radius(line->cartesianVertices()[0]) == Catch::Approx(1 + 100 / earthRadiusMeters).margin(1e-7));
    CHECK(std::isfinite(radius(line->cartesianVertices()[2])));
    line->setTerrainElevationReader(partial);
    CHECK(partial->samples == 1); // unchanged revision need not lock/sample again

    const auto loaded = std::make_shared<FixedHeights>(std::vector<double>{100, 200, 300, 400});
    line->setTerrainElevationReader(loaded);
    CHECK(loaded->samples == 1);
    CHECK(line->hasTerrainElevation(1, 1, false));
    CHECK(line->hasTerrainElevation(0, 0, true));
    CHECK(radius(line->cartesianVertices()[2]) == Catch::Approx(1 + 300 / earthRadiusMeters).margin(1e-7));

    line->setTerrainElevationReader(nullptr);
    CHECK(line->hasTerrainElevation(1, 1, false));
    for (const auto &vertex : line->cartesianVertices()) {
        CHECK(radius(vertex) == Catch::Approx(1).margin(1e-7));
    }
}

TEST_CASE("Line terrain converts sphere render vertices for a real DEM provider", "[symbol][terrain]") {
    const auto provider = std::make_shared<Tiled2dMapElevationProvider>(
        CoordinateConversionHelperInterface::independentInstance(), 1.0, RasterDemEncoding::TERRARIUM);
    const auto texture = std::make_shared<CpuOnlyTexture>();
    provider->onTilesUpdated({demTile(0, 2, 0, 0, heightGrid(650), texture)});

    const auto converter = std::make_shared<CoordinateConversionHelper>(
        CoordinateSystemFactory::getUnitSphereSystem(), false);
    const auto line = SymbolLineGeometryCache::create(converter,
        {Vec2D(.25, 0), Vec2D(1.25, 0)}, CoordinateSystemIdentifiers::EPSG4326(), true);
    REQUIRE(line);

    line->setTerrainElevationReader(makeTerrainElevationReader({provider}));
    CHECK(line->hasTerrainElevation(0, 0, false));
    REQUIRE(line->cartesianVertices().size() == 2);
    for (const auto &vertex : line->cartesianVertices()) {
        CHECK(radius(vertex) == Catch::Approx(1.0 + 650.0 / earthRadiusMeters).margin(1e-7));
    }
    CHECK(texture->attachAttempts == 0);
    CHECK(texture->pixelReadAttempts == 0);
}

TEST_CASE("DEM selection revision changes only when finer elevation data arrives", "[terrain][pose-selection]") {
    const auto provider = std::make_shared<Tiled2dMapElevationProvider>(
        CoordinateConversionHelperInterface::independentInstance(), 1.0, RasterDemEncoding::TERRARIUM);
    const auto texture = std::make_shared<CpuOnlyTexture>();
    const auto parent = demTile(0, 2, 0, 0, heightGrid(700), texture);
    const auto child = demTile(1, 2, 1, 1, heightGrid(900), texture);

    provider->onTilesUpdated({parent});
    const auto parentRevision = provider->getSelectionRevision();
    CHECK(parentRevision > 0);

    provider->onTilesUpdated({parent, child});
    const auto childRevision = provider->getSelectionRevision();
    CHECK(childRevision > parentRevision);

    // Dropping a tile or falling back to the coarser one must not trigger a new selection,
    // which would request the finer tile again and alternate between both levels.
    const auto revision = provider->getRevision();
    provider->onTilesUpdated({child});
    provider->onTilesUpdated({parent});
    CHECK(provider->getRevision() > revision);
    CHECK(provider->getSelectionRevision() == childRevision);

    // The finer tile arriving again refines the loaded data.
    provider->onTilesUpdated({parent, child});
    CHECK(provider->getSelectionRevision() > childRevision);
}
