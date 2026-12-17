/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#include "MapPitchedLabelProjection.h"
#include "CoordinateConversionHelperInterface.h"
#include "CoordinateSystemIdentifiers.h"
#include "FontLoaderResult.h"
#include "SymbolAnimationCoordinator.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "Tiled2dMapVectorSymbolLabelObject.h"
#include "TerrainElevationAccess.h"
#include "ValueKeys.h"
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <memory>

namespace {
std::vector<float> tiltedMatrix(double eastX, double eastY, double southX, double southY,
                                const Vec2I &viewport, double perspective = 0.0) {
    // At the equator/prime meridian the normal is +X, east is -Z and south is -Y.
    // Specify the independent tangent derivatives directly in screen pixels.
    std::vector<float> vp(16, 0.0f);
    vp[8] = static_cast<float>(-2.0 * eastX / viewport.x);
    vp[9] = static_cast<float>(2.0 * eastY / viewport.y);
    vp[4] = static_cast<float>(-2.0 * southX / viewport.x);
    vp[5] = static_cast<float>(2.0 * southY / viewport.y);
    vp[7] = static_cast<float>(-perspective);
    vp[15] = 1.0f;
    return vp;
}

std::shared_ptr<SymbolVectorLayerDescription> pitchStyle() {
    const auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("pitch-layout", R"json({
        "version": 8,
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [{"id": "lake", "type": "symbol", "source": "points",
                    "layout": {"text-field": "A", "text-size": 20,
                               "text-rotation-alignment": "viewport",
                               "text-pitch-alignment": ["step", ["zoom"], "map", 8, "viewport", 10, "map"]}}]
    })json", nullptr, {}, strings, {});
    if (!parsed.mapDescription || parsed.mapDescription->layers.size() != 1) return nullptr;
    return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers[0]);
}

std::shared_ptr<FontLoaderResult> labelFont() {
    std::vector<FontGlyph> glyphs;
    glyphs.emplace_back("A", Vec2D(0.7, 0), Vec2D(0.6, 1), Vec2D(0, 0.8),
                        Quad2dD(Vec2D(0, 1), Vec2D(1, 1), Vec2D(1, 0), Vec2D(0, 0)));
    return std::make_shared<FontLoaderResult>(
        nullptr, FontData(FontWrapper("test", 1, 0, Vec2D(256, 256), 32, 4), std::move(glyphs)), LoaderStatus::OK);
}

struct LabelBuffers {
    VectorModificationWrapper<float> positions{std::vector<float>(2, 0)};
    VectorModificationWrapper<float> references{std::vector<float>(3, 0)};
    VectorModificationWrapper<float> scales{std::vector<float>(2, 0)};
    VectorModificationWrapper<float> rotations{std::vector<float>(1, 0)};
    VectorModificationWrapper<uint16_t> styleIndices{std::vector<uint16_t>(1, 0)};
    VectorModificationWrapper<float> alphas{std::vector<float>(1, 0)};
    VectorModificationWrapper<float> styles{std::vector<float>(4, 0)};
    VectorModificationWrapper<float> textureCoordinates{std::vector<float>(4, 0)};

    void update(Tiled2dMapVectorSymbolLabelObject &label, double zoom, const std::vector<float> &vp,
                const Vec2I &viewport) {
        int offset = 0;
        label.updateProperties(positions, references, scales, rotations, styleIndices, alphas, styles,
                               offset, zoom, 1.0, false, 0.0, 1.0f, true, 1000, viewport, vp, Vec3D(0, 0, 0));
        REQUIRE(offset == 1);
    }
};

class MutableTerrainReader final : public TerrainElevationReader {
public:
    double heightMeters = std::numeric_limits<double>::quiet_NaN();

    std::vector<double> sample(const std::vector<Coord> &coordinates) const override {
        return std::vector<double>(coordinates.size(), heightMeters);
    }
};

void updateAnchorElevation(Tiled2dMapVectorSymbolLabelObject &label,
                           const std::shared_ptr<MutableTerrainReader> &reader) {
    const auto heights = reader->sample({Coord(CoordinateSystemIdentifiers::RENDERSYSTEM(), 0, M_PI / 2, 0)});
    REQUIRE(heights.size() == 1);
    label.setTerrainElevation(reader, heights[0] / 6378137.0);
}

std::unique_ptr<Tiled2dMapVectorSymbolLabelObject> makeLabel(
    const std::shared_ptr<SymbolVectorLayerDescription> &style, bool is3d) {
    return std::make_unique<Tiled2dMapVectorSymbolLabelObject>(
        CoordinateConversionHelperInterface::independentInstance(), std::make_shared<FeatureContext>(),
        style, std::vector<FormattedStringEntry>{{"A", 1.0f}}, "A", Vec2D(0, M_PI / 2), nullptr,
        std::unordered_map<std::string, int>{{"A", 0}}, Anchor::CENTER, TextJustify::LEFT,
        labelFont(), 0.0, 1.2, 0.0, 10, 45.0, SymbolAlignment::VIEWPORT,
        TextSymbolPlacement::POINT,
        std::make_shared<SymbolAnimationCoordinator>(Vec2D(0, 0), 0, 0, 0, 0, 0),
        nullptr, 1.0, is3d, Vec3D(0, 0, 0), 0, CoordinateSystemIdentifiers::RENDERSYSTEM());
}
}

TEST_CASE("map-pitched glyphs preserve anchor width and foreshorten with pitch") {
    const Vec2I viewport(800, 400);
    const auto vp = tiltedMatrix(100.0, 0.0, 0.0, 25.0, viewport);
    const auto unrotated = MapPitchedLabelProjection::Projection::create(
        Vec3D(1, 0, 0), Vec3D(0, 0, 0), vp, viewport, false, 0.0);
    REQUIRE(unrotated);
    CHECK(std::abs(unrotated->worldUnitsPerPixel() - 0.01) < 1e-7);
    const auto bounds = unrotated->glyphBounds({0.0, 0.0}, {1.0, 0.2});
    REQUIRE(bounds);
    CHECK(std::abs((bounds->maxX - bounds->minX) - 100.0) < 1e-4);
    CHECK(std::abs((bounds->maxY - bounds->minY) - 5.0) < 1e-4);

    const auto rotated = MapPitchedLabelProjection::Projection::create(
        Vec3D(1, 0, 0), Vec3D(0, 0, 0), vp, viewport, false, 45.0);
    REQUIRE(rotated);
    CHECK(std::abs(rotated->worldUnitsPerPixel() - unrotated->worldUnitsPerPixel()) < 1e-8);
    const auto rotatedBounds = rotated->glyphBounds({0.0, 0.0}, {1.0, 0.2});
    REQUIRE(rotatedBounds);
    CHECK(rotatedBounds->maxY - rotatedBounds->minY < 25.0); // rotation does not inflate scale at steep pitch
}

TEST_CASE("viewport and map rotation remain independent on a pitched plane") {
    const Vec2I viewport(800, 400);
    const auto vp = tiltedMatrix(70.0, 70.0, -70.0, 70.0, viewport);
    const auto viewportAligned = MapPitchedLabelProjection::Projection::create(
        Vec3D(1, 0, 0), Vec3D(0, 0, 0), vp, viewport, true, 0.0);
    const auto mapAligned = MapPitchedLabelProjection::Projection::create(
        Vec3D(1, 0, 0), Vec3D(0, 0, 0), vp, viewport, false, 0.0);
    REQUIRE(viewportAligned);
    REQUIRE(mapAligned);
    const auto viewportBaseline = viewportAligned->screenPoint({100.0 * viewportAligned->worldUnitsPerPixel(), 0.0});
    const auto mapBaseline = mapAligned->screenPoint({100.0 * mapAligned->worldUnitsPerPixel(), 0.0});
    REQUIRE(viewportBaseline);
    REQUIRE(mapBaseline);
    CHECK(std::abs(viewportBaseline->y - viewport.y * 0.5) < 1e-4);
    CHECK(mapBaseline->y > viewport.y * 0.5 + 40.0);
}

TEST_CASE("map-pitched glyph corners use perspective rather than one anchor depth") {
    const Vec2I viewport(800, 400);
    const auto vp = tiltedMatrix(100.0, 0.0, 0.0, 25.0, viewport, 1.0);
    const auto projection = MapPitchedLabelProjection::Projection::create(
        Vec3D(1, 0, 0), Vec3D(0, 0, 0), vp, viewport, false, 0.0);
    REQUIRE(projection);
    const auto top = projection->screenPoint({0.0, -0.1});
    const auto bottom = projection->screenPoint({0.0, 0.1});
    REQUIRE(top);
    REQUIRE(bottom);
    CHECK(viewport.y * 0.5 - top->y > bottom->y - viewport.y * 0.5);
}

TEST_CASE("point label layout switches pitch mode and recomputes on camera changes") {
    const auto style = pitchStyle();
    REQUIRE(style);
    const Vec2I viewport(800, 400);
    const auto vp = tiltedMatrix(100, 0, 0, 25, viewport);
    auto label = makeLabel(style, true);
    REQUIRE(label->getCharacterCount() == 1);
    LabelBuffers buffers;
    int offset = 0;
    label->setupProperties(buffers.textureCoordinates, buffers.styleIndices, offset, 5);
    REQUIRE(offset == 1);

    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->boundingBoxViewportAligned);
    const double firstHeight = label->boundingBoxViewportAligned->height;
    CHECK((buffers.styleIndices[0] & MapPitchedLabelProjection::styleIndexFlag) != 0);
    CHECK(std::abs(buffers.scales[0] - 0.12f) < 1e-5f); // 12 px / (100 px per world unit)

    buffers.update(*label, 5, tiltedMatrix(100, 0, 0, 40, viewport), viewport);
    REQUIRE(label->boundingBoxViewportAligned);
    CHECK(label->boundingBoxViewportAligned->height > firstHeight);

    auto behindCamera = vp;
    behindCamera[15] = -1.0f;
    buffers.update(*label, 5, behindCamera, viewport);
    CHECK_FALSE(label->isPlaced);
    CHECK_FALSE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] == 0.0f);
    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->boundingBoxViewportAligned);
    CHECK(label->isPlaced);

    buffers.update(*label, 8, vp, viewport);
    CHECK((buffers.styleIndices[0] & MapPitchedLabelProjection::styleIndexFlag) == 0);
    CHECK(std::abs(buffers.scales[0] - 0.03f) < 1e-5f); // 12 px / 800 px * 2
    buffers.update(*label, 10, vp, viewport);
    CHECK((buffers.styleIndices[0] & MapPitchedLabelProjection::styleIndexFlag) != 0);
    CHECK(std::abs(buffers.scales[0] - 0.12f) < 1e-5f);

    // The same style on a flat map must never emit tangent-plane glyph data.
    auto flatLabel = makeLabel(style, false);
    LabelBuffers flatBuffers;
    flatBuffers.update(*flatLabel, 5, vp, viewport);
    CHECK((flatBuffers.styleIndices[0] & MapPitchedLabelProjection::styleIndexFlag) == 0);
}

TEST_CASE("point labels distinguish missing terrain from valid zero and recover at a fixed camera") {
    const auto style = pitchStyle();
    REQUIRE(style);
    const Vec2I viewport(800, 400);
    const auto vp = tiltedMatrix(100, 0, 0, 25, viewport);
    auto label = makeLabel(style, true);
    LabelBuffers buffers;

    // A style without terrain retains its sea-level placement.
    label->setTerrainElevation(nullptr, 0.0);
    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->isPlaced);
    REQUIRE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] > 0.0f);
    CHECK(std::abs(buffers.references[0] - 1.0f) < 1e-6f);

    auto reader = std::make_shared<MutableTerrainReader>();
    updateAnchorElevation(*label, reader); // DEM not loaded yet
    buffers.update(*label, 5, vp, viewport);
    CHECK_FALSE(label->isPlaced);
    CHECK_FALSE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] == 0.0f);
    for (int i = 0; i < 3; ++i) CHECK(std::isfinite(buffers.references[i]));
    buffers.update(*label, 8, vp, viewport); // viewport-pitched text also stays hidden
    CHECK_FALSE(label->isPlaced);
    CHECK_FALSE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] == 0.0f);

    reader->heightMeters = 0.0; // a real sea-level sample is available
    updateAnchorElevation(*label, reader);
    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->isPlaced);
    REQUIRE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] > 0.0f);
    CHECK(std::abs(buffers.references[0] - 1.0f) < 1e-6f);

    reader->heightMeters = 1500.0;
    updateAnchorElevation(*label, reader);
    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->isPlaced);
    CHECK(std::abs(buffers.references[0] - (1.0 + 1500.0 / 6378137.0)) < 1e-6);

    reader->heightMeters = -400.0; // below sea level is finite, not missing
    updateAnchorElevation(*label, reader);
    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->isPlaced);
    CHECK(std::abs(buffers.references[0] - (1.0 - 400.0 / 6378137.0)) < 1e-6);

    reader->heightMeters = std::numeric_limits<double>::quiet_NaN(); // DEM evicted
    updateAnchorElevation(*label, reader);
    buffers.update(*label, 5, vp, viewport);
    CHECK_FALSE(label->isPlaced);
    CHECK_FALSE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] == 0.0f);

    label->setTerrainElevation(nullptr, 0.0); // terrain removed
    buffers.update(*label, 5, vp, viewport);
    REQUIRE(label->isPlaced);
    REQUIRE(label->boundingBoxViewportAligned);
    CHECK(buffers.alphas[0] > 0.0f);
    CHECK(std::abs(buffers.references[0] - 1.0f) < 1e-6f);

    auto flatLabel = makeLabel(style, false);
    LabelBuffers flatBuffers;
    updateAnchorElevation(*flatLabel, reader);
    flatBuffers.update(*flatLabel, 5, vp, viewport);
    CHECK(flatLabel->isPlaced);
    CHECK(flatBuffers.alphas[0] > 0.0f);
}
