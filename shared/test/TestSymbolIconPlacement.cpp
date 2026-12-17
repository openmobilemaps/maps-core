/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */

#include "CoordinateSystemFactory.h"
#include "CoordinateSystemIdentifiers.h"
#include "FontLoaderResult.h"
#include "MapConfig.h"
#include "MapScene.h"
#include "MatrixD.h"
#include "SceneInterface.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "Tiled2dMapVectorSymbolObject.h"
#include "ValueKeys.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/StubGraphicsFactory.h"
#include "helper/TestScheduler.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>

namespace {
class IconTexture final : public TextureHolderInterface {
public:
    int32_t getImageWidth() override { return 64; }
    int32_t getImageHeight() override { return 64; }
    int32_t getTextureWidth() override { return 64; }
    int32_t getTextureHeight() override { return 64; }
    int32_t attachToGraphics() override { return 0; }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getTextureRgbaBytes() override { return djinni::DataRef(0); }
    void clearFromGraphics() override {}
};

std::shared_ptr<SymbolVectorLayerDescription> roadShieldStyle() {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("shield-test", R"json({
        "version": 8,
        "sources": {"roads": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [{"id": "road_number", "type": "symbol", "source": "roads",
                    "layout": {"icon-image": "shield", "icon-size": 1,
                               "icon-offset": [0, -1.3], "symbol-placement": "line",
                               "icon-rotation-alignment": "viewport"}}]
    })json", nullptr, {}, strings, {});
    if (!parsed.mapDescription || parsed.mapDescription->layers.size() != 1) return nullptr;
    return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers.front());
}

std::shared_ptr<SymbolVectorLayerDescription> fittedPointStyle(const std::string &fit = "both", bool allowOverlap = false) {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto json = std::string(R"json({
        "version": 8,
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [{"id": "fit", "type": "symbol", "source": "points",
                    "layout": {"icon-image": "shield", "icon-size": 1,
                               "icon-text-fit": ")json") + fit + R"json(", "icon-rotation-alignment": "viewport",
                               "icon-allow-overlap": )json" + (allowOverlap ? "true" : "false") + R"json(}}]
    })json";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("fit-test", json, nullptr, {}, strings, {});
    if (!parsed.mapDescription || parsed.mapDescription->layers.size() != 1) return nullptr;
    return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers.front());
}

std::shared_ptr<SymbolVectorLayerDescription> fittedTextPointStyle(const std::string &fit) {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto json = std::string(R"json({
        "version": 8,
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [{"id": "fit", "type": "symbol", "source": "points",
                    "layout": {"text-field": "A", "text-size": 100,
                               "text-allow-overlap": true,
                               "icon-image": "shield", "icon-size": 1,
                               "icon-offset": [3, -5], "icon-text-fit-padding": [2, 6, 8, 4],
                               "icon-text-fit": ")json") + fit + R"json(",
                               "icon-rotation-alignment": "viewport"}}]
    })json";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("fit-text-test", json, nullptr, {}, strings, {});
    if (!parsed.mapDescription || parsed.mapDescription->layers.size() != 1) return nullptr;
    return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers.front());
}

std::shared_ptr<SymbolVectorLayerDescription> anchoredFittedPointStyle(bool withText, bool textAllowOverlap,
                                                                       const std::string &anchor) {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto json = std::string(R"json({
        "version": 8,
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [{"id": "fit", "type": "symbol", "source": "points",
                    "metadata": {"interactable": true},
                    "layout": {"icon-image": "shield", "icon-size": 1,
                               "icon-anchor": ")json") + anchor + R"json(",
                               "icon-text-fit": "both", "icon-rotation-alignment": "viewport",
                               "icon-allow-overlap": false,
                               "text-field": ")json" + (withText ? "A" : "") + R"json(", "text-size": 10,
                               "text-allow-overlap": )json" + (textAllowOverlap ? "true" : "false") + R"json(}}]
    })json";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("anchor-fit-test", json, nullptr, {}, strings, {});
    if (!parsed.mapDescription || parsed.mapDescription->layers.size() != 1) return nullptr;
    return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers.front());
}

std::shared_ptr<SymbolVectorLayerDescription> pitchedFittedPointStyle(bool allowOverlap = false) {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto json = std::string(R"json({
        "version": 8,
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [{"id": "fit", "type": "symbol", "source": "points",
                    "layout": {"text-field": "A", "text-size": 20,
                               "text-pitch-alignment": "map", "text-rotation-alignment": "map",
                               "icon-image": "shield", "icon-size": 1,
                               "icon-text-fit": "both", "icon-rotation-alignment": "map",
                               "text-allow-overlap": )json") + (allowOverlap ? "true" : "false") +
        R"json(, "icon-allow-overlap": )json" + (allowOverlap ? "true" : "false") + R"json(}}]
    })json";
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("pitch-fit-test", json, nullptr, {}, strings, {});
    if (!parsed.mapDescription || parsed.mapDescription->layers.size() != 1) return nullptr;
    return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers.front());
}

std::shared_ptr<FontLoaderResult> labelFont() {
    std::vector<FontGlyph> glyphs;
    glyphs.emplace_back("A", Vec2D(0.7, 0), Vec2D(0.6, 1), Vec2D(0, 0.8),
                        Quad2dD(Vec2D(0, 1), Vec2D(1, 1), Vec2D(1, 0), Vec2D(0, 0)));
    return std::make_shared<FontLoaderResult>(
        nullptr, FontData(FontWrapper("test", 1, 0, Vec2D(256, 256), 32, 4), std::move(glyphs)), LoaderStatus::OK);
}

std::vector<float> pitchedMatrix(const Vec2I &viewport, double southY) {
    std::vector<float> vp(16, 0.0f);
    vp[8] = -200.0f / viewport.x;
    vp[5] = static_cast<float>(2.0 * southY / viewport.y);
    vp[15] = 1.0f;
    return vp;
}

std::vector<double> depthTestMatrix() {
    std::vector<double> projection(16, 0.0), view(16, 0.0), vp(16, 0.0);
    MatrixD::perspectiveM(projection, 0, 60.0, 1.0, 0.1, 10.0);
    MatrixD::setLookAtM(view, 0, 2.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0);
    MatrixD::multiplyMM(vp, 0, projection, 0, view, 0);
    return vp;
}

struct IconBuffers {
    VectorModificationWrapper<float> positions{std::vector<float>(3, 0)};
    VectorModificationWrapper<float> scales{std::vector<float>(2, 0)};
    VectorModificationWrapper<float> rotations{std::vector<float>(1, 0)};
    VectorModificationWrapper<float> alphas{std::vector<float>(1, 0)};
    VectorModificationWrapper<float> offsets{std::vector<float>(2, 0)};
    VectorModificationWrapper<float> textureCoordinates{std::vector<float>(4, 0)};
};
} // namespace

TEST_CASE("Viewport road shields use pixel offsets and ignore line bearing", "[symbol][icon]") {
    constexpr float ppi = 326.0f;
    constexpr double density = ppi / 160.0;
    auto style = roadShieldStyle();
    REQUIRE(style);
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto scheduler = std::make_shared<TestScheduler>();
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          scheduler, ppi, true);
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::LINESTRING, FeatureContext::mapType{}, 1);
    const RectCoord bounds(Coord(4326, -1, 1, 0), Coord(4326, 1, -1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    auto coordinators = std::make_shared<SymbolAnimationCoordinatorMap>();
    Tiled2dMapVectorSymbolObject symbol(map, nullptr, nullptr, tile, "road_number", style, feature,
                                        {}, "", Vec2D(0, 0), nullptr, {}, {}, Anchor::CENTER, 65.0,
                                        TextJustify::CENTER, TextSymbolPlacement::LINE, false, coordinators,
                                        nullptr, style->getUsedKeys(), 0, false, density, true, Vec3D(0, 0, 0), 0);
    REQUIRE(symbol.getInstanceCounts().icons == 1);
    const auto iconId = SpriteIconId("shield");
    const std::unordered_map<SpriteIconId, ResolvedSpriteIconId> sprites{{iconId, {0, 0}}};
    REQUIRE(symbol.getUpdatedSpriteIconRef(15, sprites));
    const SpriteDesc sprite{0, 0, 40, 18, 1.0f};
    auto texture = std::make_shared<IconTexture>();

    for (const auto viewport : {Vec2I(1179, 2556), Vec2I(2556, 1179)}) {
        symbol.setTerrainElevation(nullptr, 0.0);
        IconBuffers buffers;
        uint32_t offset = 0;
        symbol.updateIconProperties(buffers.positions, buffers.scales, buffers.rotations, buffers.alphas,
                                    buffers.offsets, buffers.textureCoordinates, offset, 15, 1.0, 37.0, 1000,
                                    viewport, texture, {sprite});
        REQUIRE(offset == 1);
        CHECK(buffers.rotations[0] == Catch::Approx(0));
        CHECK(buffers.scales[0] == Catch::Approx(160.0 / viewport.x));
        CHECK(buffers.scales[1] == Catch::Approx(72.0 / viewport.y));
        CHECK(buffers.offsets[0] == Catch::Approx(0));
        CHECK(buffers.offsets[1] == Catch::Approx(2 * 1.3 * density / viewport.y));
        CHECK(buffers.positions[0] == Catch::Approx(1).margin(1e-7));
        CHECK(buffers.positions[1] == Catch::Approx(0).margin(1e-6));
        CHECK(buffers.positions[2] == Catch::Approx(0).margin(1e-7));
    }

    const auto presentation = symbol.getStatePresentation(15, sprite, style->style);
    CHECK(presentation.width == Catch::Approx(80));
    CHECK(presentation.height == Catch::Approx(36));
    CHECK(presentation.offsetY == Catch::Approx(-1.3 * density));
}

TEST_CASE("3D fitted viewport icons retain their heading and pixel size", "[symbol][icon]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 2.0f, true);
    const RectCoord bounds(Coord(4326, -1, 1, 0), Coord(4326, 1, -1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    const SpriteDesc sprite{0, 0, 40, 18, 1.0f};
    auto texture = std::make_shared<IconTexture>();
    for (const auto &fit : {"none", "width", "height", "both"}) {
        auto style = fittedPointStyle(fit);
        REQUIRE(style);
        auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 2);
        const auto makeSymbol = [&]() {
            return std::make_unique<Tiled2dMapVectorSymbolObject>(
                map, nullptr, nullptr, tile, "fit", style, feature,
                std::vector<FormattedStringEntry>{}, "", Vec2D(0, 0), nullptr,
                std::vector<std::string>{}, std::unordered_map<std::string, int>{},
                Anchor::CENTER, std::nullopt, TextJustify::CENTER, TextSymbolPlacement::POINT,
                false, std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                style->getUsedKeys(), 0, false, 2.0, true, Vec3D(0, 0, 0), 0);
        };
        auto symbol = makeSymbol();
        IconBuffers buffers;
        VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
        for (const auto viewport : {Vec2I(1179, 2556), Vec2I(2556, 1179)}) {
            // Normal icons have a separate cache without a viewport key. The
            // resize regression below targets the stretched-icon cache.
            if (std::string(fit) == "none") symbol = makeSymbol();
            REQUIRE(symbol->getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));
            uint32_t offset = 0;
            if (symbol->getInstanceCounts().stretchedIcons == 1) {
                symbol->updateStretchIconProperties(buffers.positions, buffers.scales, buffers.rotations,
                    buffers.alphas, stretchInfos, buffers.textureCoordinates, offset, 15, 1e-6, 37.0,
                    1000, viewport, texture, {sprite});
            } else {
                REQUIRE(symbol->getInstanceCounts().icons == 1);
                symbol->updateIconProperties(buffers.positions, buffers.scales, buffers.rotations,
                    buffers.alphas, buffers.offsets, buffers.textureCoordinates, offset, 15, 1e-6, 37.0,
                    1000, viewport, texture, {sprite});
            }
            REQUIRE(offset == 1);
            CHECK(buffers.rotations[0] == Catch::Approx(0.0));
            CHECK(buffers.scales[0] == Catch::Approx(160.0 / viewport.x));
            CHECK(buffers.scales[1] == Catch::Approx(72.0 / viewport.y));
        }
    }
}

TEST_CASE("Fitted icon atlas Y ranges keep asymmetric sprites upright", "[symbol][icon][stretch-orientation]") {
    // Nonzero atlas origin and different top/bottom rows expose a vertical flip.
    // Both backends sample atlasY = startY + extentY * (1 - localV).
    const SpriteDesc sprite{5, 17, 40, 18, 1.0f};
    for (const bool is3d : {false, true}) {
        CAPTURE(is3d);
        auto style = fittedPointStyle();
        REQUIRE(style);
        auto context = std::make_shared<CameraTestRenderingContext>();
        auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
        auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                              std::make_shared<TestScheduler>(), 2.0f, is3d);
        auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 2);
        const RectCoord bounds(Coord(4326, -1, 1, 0), Coord(4326, 1, -1, 0));
        const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
        Tiled2dMapVectorSymbolObject symbol(map, nullptr, nullptr, tile, "fit", style, feature,
                                            {}, "", Vec2D(0, 0), nullptr, {}, {}, Anchor::CENTER, std::nullopt,
                                            TextJustify::CENTER, TextSymbolPlacement::POINT, false,
                                            std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                                            style->getUsedKeys(), 0, false, 2.0, is3d, Vec3D(0, 0, 0), 0);
        REQUIRE(symbol.getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));
        IconBuffers icon;
        VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
        // Reusing the same buffers also checks that the cached range is not flipped twice.
        for (int frame = 0; frame < 2; ++frame) {
            uint32_t offset = 0;
            symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                               stretchInfos, icon.textureCoordinates, offset, 15, 1e-6, 0.0,
                                               1000, Vec2I(800, 600), std::make_shared<IconTexture>(), {sprite});
            REQUIRE(offset == 1);
            const float topV = is3d ? 0.0f : 1.0f;
            const auto sampleY = [&](float v) {
                return (icon.textureCoordinates[1] + icon.textureCoordinates[3] * (1.0f - v)) * 64.0f;
            };
            CHECK(sampleY(topV) == Catch::Approx(17.5f));
            CHECK(sampleY(1.0f - topV) == Catch::Approx(34.5f));
            CHECK(icon.textureCoordinates[0] * 64.0f == Catch::Approx(5.5f));
            CHECK(icon.textureCoordinates[2] * 64.0f == Catch::Approx(39.0f));
        }
    }
}

TEST_CASE("3D text fitting changes only selected icon axes and keeps pixel offsets", "[symbol][icon]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 1.0f, true);
    const auto renderSystem = CoordinateSystemIdentifiers::RENDERSYSTEM();
    const RectCoord bounds(Coord(renderSystem, -1, 2, 0), Coord(renderSystem, 1, 1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    const Vec2I viewport(800, 400);
    auto texture = std::make_shared<IconTexture>();

    struct MeasuredIcon {
        double width;
        double height;
        double boxCenterX;
        double boxCenterY;
    };
    const auto measure = [&](const std::string &fit, bool useContentBox) -> MeasuredIcon {
        auto style = fittedTextPointStyle(fit);
        REQUIRE(style);
        auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 2);
        Tiled2dMapVectorSymbolObject symbol(map, nullptr, labelFont(), tile, "fit", style, feature,
                                            {{"A", 1.0f}}, "A", Vec2D(0, M_PI / 2), nullptr, {}, {{"A", 0}},
                                            Anchor::CENTER, std::nullopt, TextJustify::LEFT,
                                            TextSymbolPlacement::POINT, false,
                                            std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                                            style->getUsedKeys(), 0, false, 1.0, true, Vec3D(0, 0, 0), 0);
        symbol.isCoordinateOwner = true;
        symbol.animationCoordinator->setColliding(false);
        symbol.animationCoordinator->enableAnimations(false);
        symbol.setTerrainElevation(nullptr, 0.0);
        REQUIRE(symbol.getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));

        VectorModificationWrapper<float> textPositions{std::vector<float>(2, 0.0f)};
        VectorModificationWrapper<float> textReferences{std::vector<float>(3, 0.0f)};
        VectorModificationWrapper<float> textScales{std::vector<float>(2, 0.0f)};
        VectorModificationWrapper<float> textRotations{std::vector<float>(1, 0.0f)};
        VectorModificationWrapper<uint16_t> textStyleIndices{std::vector<uint16_t>(1, 0)};
        VectorModificationWrapper<float> textAlphas{std::vector<float>(1, 0.0f)};
        VectorModificationWrapper<float> textStyles{std::vector<float>(4, 0.0f)};
        int textOffset = 0;
        symbol.updateTextProperties(textPositions, textReferences, textScales, textRotations,
                                    textStyleIndices, textAlphas, textStyles, textOffset, 15,
                                    1e-6, 0.0, 1000, viewport, pitchedMatrix(viewport, 100.0), Vec3D(0, 0, 0));
        REQUIRE(textOffset == 1);

        SpriteDesc sprite{0, 0, 40, 18, 1.0f};
        if (useContentBox) sprite.content = std::array<float, 4>{2.0f, 4.0f, 35.0f, 16.0f};
        IconBuffers icon;
        uint32_t iconOffset = 0;
        if (fit == "none") {
            REQUIRE(symbol.getInstanceCounts().icons == 1);
            symbol.updateIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                        icon.offsets, icon.textureCoordinates, iconOffset, 15,
                                        1e-6, 0.0, 1000, viewport, texture, {sprite});
        } else {
            REQUIRE(symbol.getInstanceCounts().stretchedIcons == 1);
            VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
            symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                               stretchInfos, icon.textureCoordinates, iconOffset, 15,
                                               1e-6, 0.0, 1000, viewport, texture, {sprite});
        }
        REQUIRE(iconOffset == 1);
        const auto box = symbol.getViewportAlignedBoundingBox(15, false, true);
        REQUIRE(box); // text allows overlap, so this is the icon's collision rectangle
        return {icon.scales[0] * viewport.x / 2.0, icon.scales[1] * viewport.y / 2.0,
                box->x + box->width / 2.0, box->y + box->height / 2.0};
    };

    for (const bool useContentBox : {false, true}) {
        const auto none = measure("none", useContentBox);
        const auto width = measure("width", useContentBox);
        const auto height = measure("height", useContentBox);
        const auto both = measure("both", useContentBox);
        CHECK(none.width == Catch::Approx(40.0));
        CHECK(none.height == Catch::Approx(18.0));
        CHECK(width.width > none.width);
        CHECK(width.height == Catch::Approx(none.height));
        CHECK(height.width == Catch::Approx(none.width));
        CHECK(height.height > none.height);
        CHECK(both.width == Catch::Approx(width.width));
        CHECK(both.height == Catch::Approx(height.height));

        const double expectedOffsetX = useContentBox ? -1.5 : -2.0;
        const double expectedOffsetY = useContentBox ? -6.0 : -2.0;
        for (const auto fitted : {width, height, both}) {
            CHECK(fitted.boxCenterX == Catch::Approx(expectedOffsetX).margin(0.01));
            CHECK(fitted.boxCenterY == Catch::Approx(expectedOffsetY).margin(0.01));
        }
    }
}

TEST_CASE("2D fitted icons retain map-scaled dimensions", "[symbol][icon]") {
    auto style = fittedPointStyle();
    REQUIRE(style);
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 2.0f, false);
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 2);
    const RectCoord bounds(Coord(4326, -1, 1, 0), Coord(4326, 1, -1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    Tiled2dMapVectorSymbolObject symbol(map, nullptr, nullptr, tile, "fit", style, feature,
                                        {}, "", Vec2D(0, 0), nullptr, {}, {}, Anchor::CENTER, std::nullopt,
                                        TextJustify::CENTER, TextSymbolPlacement::POINT, false,
                                        std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                                        style->getUsedKeys(), 0, false, 2.0, false, Vec3D(0, 0, 0), 0);
    REQUIRE(symbol.getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));
    IconBuffers icon;
    VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
    uint32_t offset = 0;
    symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                       stretchInfos, icon.textureCoordinates, offset, 15, 3.0, 0.0,
                                       1000, Vec2I(800, 600), std::make_shared<IconTexture>(),
                                       {SpriteDesc{0, 0, 40, 18, 1.0f}});
    REQUIRE(offset == 1);
    CHECK(icon.scales[0] == Catch::Approx(240.0));
    CHECK(icon.scales[1] == Catch::Approx(108.0));
}

TEST_CASE("3D fitted shields follow their map-pitched text projection", "[symbol][icon][map-pitch]") {
    auto style = pitchedFittedPointStyle();
    REQUIRE(style);
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 1.0f, true);
    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 3);
    const auto renderSystem = CoordinateSystemIdentifiers::RENDERSYSTEM();
    const RectCoord bounds(Coord(renderSystem, -1, 2, 0), Coord(renderSystem, 1, 1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    Tiled2dMapVectorSymbolObject symbol(map, nullptr, labelFont(), tile, "fit", style, feature,
                                        {{"A", 1.0f}}, "A", Vec2D(0, M_PI / 2), nullptr, {}, {{"A", 0}},
                                        Anchor::CENTER, std::nullopt, TextJustify::LEFT,
                                        TextSymbolPlacement::POINT, false,
                                        std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                                        style->getUsedKeys(), 0, false, 1.0, true, Vec3D(0, 0, 0), 0);
    REQUIRE(symbol.getInstanceCounts().textCharacters == 1);
    REQUIRE(symbol.getInstanceCounts().stretchedIcons == 1);
    REQUIRE(symbol.getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));
    symbol.animationCoordinator->setColliding(false);
    symbol.animationCoordinator->enableAnimations(false);
    symbol.setTerrainElevation(nullptr, 0.0);
    const Vec2I viewport(800, 400);
    IconBuffers icon;
    VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
    VectorModificationWrapper<float> textPositions{std::vector<float>(2, 0.0f)};
    VectorModificationWrapper<float> textReferences{std::vector<float>(3, 0.0f)};
    VectorModificationWrapper<float> textScales{std::vector<float>(2, 0.0f)};
    VectorModificationWrapper<float> textRotations{std::vector<float>(1, 0.0f)};
    VectorModificationWrapper<uint16_t> textStyleIndices{std::vector<uint16_t>(1, 0)};
    VectorModificationWrapper<float> textAlphas{std::vector<float>(1, 0.0f)};
    VectorModificationWrapper<float> textStyles{std::vector<float>(4, 0.0f)};
    auto texture = std::make_shared<IconTexture>();
    const SpriteDesc sprite{5, 17, 40, 18, 1.0f};

    float shallowScale = 0.0f;
    double shallowHeight = 0.0;
    for (const double southY : {100.0, 25.0}) {
        int textOffset = 0;
        symbol.updateTextProperties(textPositions, textReferences, textScales, textRotations,
                                    textStyleIndices, textAlphas, textStyles, textOffset, 15,
                                    1e-6, 0.0, 1000, viewport, pitchedMatrix(viewport, southY), Vec3D(0, 0, 0));
        REQUIRE(textOffset == 1);
        uint32_t iconOffset = 0;
        symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                           stretchInfos, icon.textureCoordinates, iconOffset, 15, 1e-6, 0.0,
                                           1000, viewport, texture, {sprite});
        REQUIRE(iconOffset == 1);
        CHECK((icon.textureCoordinates[1] + icon.textureCoordinates[3]) * 64.0f == Catch::Approx(17.5f));
        CHECK(icon.textureCoordinates[1] * 64.0f == Catch::Approx(34.5f));
        CHECK(icon.scales[0] < 0.0f); // signed scale selects tangent-plane projection in both backends
        CHECK(icon.scales[1] > 0.01f);
        CHECK(icon.alphas[0] > 0.0f);
        const auto projectedBounds = symbol.getViewportAlignedBoundingBox(15, false, false);
        REQUIRE(projectedBounds);
        if (southY == 100.0) {
            shallowScale = icon.scales[1];
            shallowHeight = projectedBounds->height;
        } else {
            CHECK(icon.scales[1] == Catch::Approx(shallowScale)); // pitch changes projected size, not world size
            CHECK(projectedBounds->height < shallowHeight);
        }
    }

    auto behindCamera = pitchedMatrix(viewport, 25.0);
    behindCamera[15] = -1.0f;
    int textOffset = 0;
    symbol.updateTextProperties(textPositions, textReferences, textScales, textRotations,
                                textStyleIndices, textAlphas, textStyles, textOffset, 15,
                                1.0, 0.0, 1000, viewport, behindCamera, Vec3D(0, 0, 0));
    uint32_t iconOffset = 0;
    symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                       stretchInfos, icon.textureCoordinates, iconOffset, 15, 1.0, 0.0,
                                       1000, viewport, texture, {sprite});
    CHECK(icon.alphas[0] == 0.0f); // failed map projection cannot leave a detached billboard shield
}

TEST_CASE("3D fitted icon bounds and clicks follow a noncenter anchor beside text", "[symbol][icon][collision]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    const Vec2I viewport(200, 200);
    context->setViewportSize(viewport);
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 1.0f, true);
    const auto renderSystem = CoordinateSystemIdentifiers::RENDERSYSTEM();
    const RectCoord bounds(Coord(renderSystem, -1, 2, 0), Coord(renderSystem, 1, 1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    const auto vp = depthTestMatrix();
    const std::vector<float> textVp(vp.begin(), vp.end());
    auto movedVp = vp;
    movedVp[0] *= 1.4;
    movedVp[5] *= 0.8;
    const std::vector<float> movedTextVp(movedVp.begin(), movedVp.end());
    const Vec3D origin(0, 0, 0);
    const Vec3D eye(2, 0, 0);
    auto texture = std::make_shared<IconTexture>();
    const SpriteDesc sprite{0, 0, 40, 18, 1.0f};
    auto strings = ValueKeys::newStringInterner();

    const auto measure = [&](const std::string &anchor, bool withText, bool textOverlap,
                             std::optional<CircleD> click, bool moveCamera = false) {
        auto style = anchoredFittedPointStyle(withText, textOverlap, anchor);
        REQUIRE(style);
        auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 3);
        Tiled2dMapVectorSymbolObject symbol(map, nullptr, withText ? labelFont() : nullptr, tile, "fit", style, feature,
                                            withText ? std::vector<FormattedStringEntry>{{"A", 1.0f}} : std::vector<FormattedStringEntry>{},
                                            withText ? "A" : "", Vec2D(0, M_PI / 2), nullptr, {},
                                            withText ? std::unordered_map<std::string, int>{{"A", 0}} : std::unordered_map<std::string, int>{},
                                            Anchor::CENTER, std::nullopt, TextJustify::LEFT,
                                            TextSymbolPlacement::POINT, false,
                                            std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                                            style->getUsedKeys(), 0, false, 1.0, true, origin, 0);
        symbol.isCoordinateOwner = true;
        symbol.animationCoordinator->setColliding(false);
        symbol.animationCoordinator->enableAnimations(false);
        symbol.setTerrainElevation(nullptr, 0.0);
        REQUIRE(symbol.getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));

        VectorModificationWrapper<float> textPositions{std::vector<float>(2, 0.0f)};
        VectorModificationWrapper<float> textReferences{std::vector<float>(3, 0.0f)};
        VectorModificationWrapper<float> textScales{std::vector<float>(2, 0.0f)};
        VectorModificationWrapper<float> textRotations{std::vector<float>(1, 0.0f)};
        VectorModificationWrapper<uint16_t> textStyleIndices{std::vector<uint16_t>(1, 0)};
        VectorModificationWrapper<float> textAlphas{std::vector<float>(1, 0.0f)};
        VectorModificationWrapper<float> textStyles{std::vector<float>(4, 0.0f)};
        if (withText) {
            int textOffset = 0;
            symbol.updateTextProperties(textPositions, textReferences, textScales, textRotations,
                                        textStyleIndices, textAlphas, textStyles, textOffset, 15,
                                        0.01, 0.0, 1000, viewport, textVp, origin);
            REQUIRE(textOffset == 1);
        }

        IconBuffers icon;
        VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
        uint32_t iconOffset = 0;
        symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                           stretchInfos, icon.textureCoordinates, iconOffset, 15, 0.01, 0.0,
                                           1000, viewport, texture, {sprite});
        REQUIRE(iconOffset == 1);
        if (moveCamera && withText) {
            int textOffset = 0;
            symbol.updateTextProperties(textPositions, textReferences, textScales, textRotations,
                                        textStyleIndices, textAlphas, textStyles, textOffset, 15,
                                        0.01, 0.0, 1001, viewport, movedTextVp, origin);
            REQUIRE(textOffset == 1);
        }
        auto box = symbol.getViewportAlignedBoundingBox(15, false, true);
        REQUIRE(box);
        Vec4D temp1(0, 0, 0, 0), temp2(0, 0, 0, 0);
        const auto &currentVp = moveCamera ? movedVp : vp;
        CollisionUtil::CollisionEnvironment env(currentVp, true, temp1, temp2, viewport.x * 0.5, viewport.y * 0.5,
                                                 0, 1, origin, eye);
        auto projected = CollisionUtil::getProjectedRectangle(*box, env);
        REQUIRE(projected);
        if (click) {
            CHECK(symbol.onClickConfirmed(*click, 15, env, strings));
        }
        return *projected;
    };

    for (const auto &anchor : {"center", "left", "top", "bottom"}) {
        const auto iconOnly = measure(anchor, false, false, std::nullopt);
        const CircleD iconCenter(iconOnly.x + iconOnly.width * 0.5,
                                 iconOnly.y + iconOnly.height * 0.5, 1.0);
        const auto iconWithOverlappingText = measure(anchor, true, true, iconCenter);
        CHECK(iconWithOverlappingText.x == Catch::Approx(iconOnly.x).margin(0.1));
        CHECK(iconWithOverlappingText.y == Catch::Approx(iconOnly.y).margin(0.1));
        CHECK(iconWithOverlappingText.width == Catch::Approx(iconOnly.width).margin(0.1));
        CHECK(iconWithOverlappingText.height == Catch::Approx(iconOnly.height).margin(0.1));

        // Default text collision includes the label as well as the displaced icon.
        const auto combined = measure(anchor, true, false, iconCenter);
        CHECK(combined.x <= iconOnly.x + 0.1);
        CHECK(combined.y <= iconOnly.y + 0.1);
        CHECK(combined.x + combined.width >= iconOnly.x + iconOnly.width - 0.1);
        CHECK(combined.y + combined.height >= iconOnly.y + iconOnly.height - 0.1);

        // Reproject the same fitted symbol after a camera change without
        // regenerating its icon instance buffer.
        const auto movedIconOnly = measure(anchor, false, false, std::nullopt, true);
        const auto movedWithText = measure(anchor, true, true, std::nullopt, true);
        CHECK(movedWithText.x == Catch::Approx(movedIconOnly.x).margin(0.1));
        CHECK(movedWithText.y == Catch::Approx(movedIconOnly.y).margin(0.1));
        CHECK(movedWithText.width == Catch::Approx(movedIconOnly.width).margin(0.1));
        CHECK(movedWithText.height == Catch::Approx(movedIconOnly.height).margin(0.1));
    }
}

TEST_CASE("3D symbol anchors remain visibility tested when all components allow overlap", "[symbol][depth]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto scene = SceneInterface::create(std::make_shared<StubGraphicsFactory>(), nullptr, context);
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                          std::make_shared<TestScheduler>(), 1.0f, true);
    const auto renderSystem = CoordinateSystemIdentifiers::RENDERSYSTEM();
    const RectCoord bounds(Coord(renderSystem, -1, 2, 0), Coord(renderSystem, 1, 1, 0));
    const Tiled2dMapVersionedTileInfo tile(Tiled2dMapTileInfo(bounds, 0, 0, 0, 15, 15), 0);
    const Vec2I viewport(100, 100);
    const auto vp = depthTestMatrix();
    const Vec3D eye(2, 0, 0);
    const auto texture = std::make_shared<IconTexture>();
    const SpriteDesc sprite{0, 0, 40, 18, 1.0f};
    const std::vector<float> nearDepth(16, -1.0f), farDepth(16, 1.0f);

    for (const bool pitched : {false, true}) {
        for (const bool allowOverlap : {false, true}) {
            auto style = pitched ? pitchedFittedPointStyle(allowOverlap) : fittedPointStyle("both", allowOverlap);
            REQUIRE(style);
            auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::POINT, FeatureContext::mapType{}, 3);
            Tiled2dMapVectorSymbolObject symbol(map, nullptr, pitched ? labelFont() : nullptr, tile, "fit", style, feature,
                                                pitched ? std::vector<FormattedStringEntry>{{"A", 1.0f}} : std::vector<FormattedStringEntry>{},
                                                pitched ? "A" : "", Vec2D(0, M_PI / 2), nullptr, {},
                                                pitched ? std::unordered_map<std::string, int>{{"A", 0}} : std::unordered_map<std::string, int>{},
                                                Anchor::CENTER, std::nullopt, TextJustify::LEFT,
                                                TextSymbolPlacement::POINT, false,
                                                std::make_shared<SymbolAnimationCoordinatorMap>(), nullptr,
                                                style->getUsedKeys(), 0, false, 1.0, true, Vec3D(0, 0, 0), 0);
            symbol.isCoordinateOwner = true;
            symbol.animationCoordinator->setColliding(false);
            symbol.animationCoordinator->enableAnimations(false);
            symbol.setTerrainElevation(nullptr, 0.0);
            REQUIRE(symbol.getUpdatedSpriteIconRef(15, {{SpriteIconId("shield"), {0, 0}}}));

            if (pitched) {
                VectorModificationWrapper<float> textPositions{std::vector<float>(2, 0.0f)};
                VectorModificationWrapper<float> textReferences{std::vector<float>(3, 0.0f)};
                VectorModificationWrapper<float> textScales{std::vector<float>(2, 0.0f)};
                VectorModificationWrapper<float> textRotations{std::vector<float>(1, 0.0f)};
                VectorModificationWrapper<uint16_t> textStyleIndices{std::vector<uint16_t>(1, 0)};
                VectorModificationWrapper<float> textAlphas{std::vector<float>(1, 0.0f)};
                VectorModificationWrapper<float> textStyles{std::vector<float>(4, 0.0f)};
                int textOffset = 0;
                symbol.updateTextProperties(textPositions, textReferences, textScales, textRotations,
                                            textStyleIndices, textAlphas, textStyles, textOffset, 15,
                                            1e-6, 0.0, 1000, viewport, pitchedMatrix(viewport, 25.0), Vec3D(0, 0, 0));
                REQUIRE(textOffset == 1);
            }

            IconBuffers icon;
            VectorModificationWrapper<float> stretchInfos{std::vector<float>(10, 1.0f)};
            uint32_t iconOffset = 0;
            symbol.updateStretchIconProperties(icon.positions, icon.scales, icon.rotations, icon.alphas,
                                               stretchInfos, icon.textureCoordinates, iconOffset, 15, 1e-6, 0.0,
                                               1000, viewport, texture, {sprite});
            REQUIRE(iconOffset == 1);
            REQUIRE(symbol.getViewportAlignedBoundingBox(15, false, false));
            CHECK(static_cast<bool>(symbol.getViewportAlignedBoundingBox(15, false, true)) == !allowOverlap);

            auto visible = std::make_shared<CollisionGrid>(vp, viewport, 0.0f, false, true,
                                                           Vec3D(0, 0, 0), eye, farDepth.data(), Vec2I(4, 4));
            symbol.collisionDetection(15, 0.0, 1e-6, visible);
            CHECK_FALSE(symbol.animationCoordinator->isColliding());

            auto occluded = std::make_shared<CollisionGrid>(vp, viewport, 0.0f, false, true,
                                                            Vec3D(0, 0, 0), eye, nearDepth.data(), Vec2I(4, 4));
            symbol.collisionDetection(15, 0.0, 1e-6, occluded);
            CHECK(symbol.animationCoordinator->isColliding());

            // Visibility must also work without a terrain depth snapshot, including
            // the overlap path that submits no collision primitives.
            auto farSide = std::make_shared<CollisionGrid>(vp, viewport, 0.0f, false, true,
                                                           Vec3D(0, 0, 0), Vec3D(-2, 0, 0));
            symbol.collisionDetection(15, 0.0, 1e-6, farSide);
            CHECK(symbol.animationCoordinator->isColliding());

            auto behindVp = vp;
            for (auto &element : behindVp) element = -element;
            auto behind = std::make_shared<CollisionGrid>(behindVp, viewport, 0.0f, false, true,
                                                          Vec3D(0, 0, 0), eye);
            symbol.collisionDetection(15, 0.0, 1e-6, behind);
            CHECK(symbol.animationCoordinator->isColliding());

            auto clear = std::make_shared<CollisionGrid>(vp, viewport, 0.0f, false, true,
                                                         Vec3D(0, 0, 0), eye);
            symbol.collisionDetection(15, 0.0, 1e-6, clear);
            CHECK_FALSE(symbol.animationCoordinator->isColliding());
        }
    }
}
