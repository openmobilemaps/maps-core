#include "GeoJsonTypes.h"
#include "Epsg3857Tiled2dMapLayerConfig.h"
#include "LineVectorLayerDescription.h"
#include "PolygonVectorLayerDescription.h"
#include "RasterVectorLayerDescription.h"
#include "RasterDemSourceDescription.h"
#include "RasterMaskRenderObject.h"
#include "RenderObject.h"
#include "RenderPass.h"
#include "SpriteData.h"
#include "SymbolVectorLayerDescription.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "Tiled2dMapVectorLayer.h"
#include "Tiled2dMapVectorPolygonTile.h"
#include "Tiled2dMapVectorSourceVectorTileDataManager.h"
#include "Tiled2dMapVectorTile.h"
#include "Tiled2dMapVectorStyleParser.h"
#include "Tiled2dMapVectorSymbolState.h"

#include "helper/TestData.h"
#include "helper/TestLocalDataProvider.h"
#include "helper/TestScheduler.h"

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

TEST_CASE("Terrain fill single coverage is opt-in and survives cloning", "[style]") {
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", R"({
            "version": 8,
            "sources": {"v": {"type": "vector", "tiles": ["https://example.com/{z}/{x}/{y}"]}},
            "layers": [
                {"id": "default", "type": "fill", "source": "v", "source-layer": "fill"},
                {"id": "enabled", "type": "fill", "source": "v", "source-layer": "fill",
                 "metadata": {"single-coverage": true}},
                {"id": "disabled", "type": "fill", "source": "v", "source-layer": "fill",
                 "metadata": {"single-coverage": false}}
            ]
        })", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    REQUIRE(parsed.mapDescription->layers.size() == 3);
    for (const auto &layer : parsed.mapDescription->layers) {
        REQUIRE(layer->getType() == VectorLayerType::polygon);
        const auto &fill = static_cast<const PolygonVectorLayerDescription &>(*layer);
        CHECK(fill.singleCoverage == (fill.identifier == "enabled"));
        const auto clone = layer->clone();
        CHECK(static_cast<const PolygonVectorLayerDescription &>(*clone).singleCoverage == fill.singleCoverage);
    }
}

class TestGeoJSONTileDelegate : public GeoJSONTileDelegate, public ActorObject {
  public:
    virtual ~TestGeoJSONTileDelegate() = default;

    bool didLoadCalled = false;
    bool failedToLoadCalled = false;

    void didLoad(uint8_t maxZoom) override { didLoadCalled = true; }

    void failedToLoad() override { failedToLoadCalled = true; }
};

class TestVectorLayer : public Tiled2dMapVectorLayer {
  public:
    using Tiled2dMapVectorLayer::Tiled2dMapVectorLayer;
    using Tiled2dMapVectorLayer::getSpriteReadyState;
    using Tiled2dMapVectorLayer::didFailSpriteData;
    using Tiled2dMapVectorLayer::didLoadSpriteData;

    void setDescription(const std::shared_ptr<VectorMapDescription> &description) {
        setMapDescription(description);
    }

    void finishStyleLoading() {
        didLoadStyleJson(std::nullopt);
    }
};

TEST_CASE("TestStyleParser", "[GeoJson inline]") {
    auto jsonString = TestData::readFileToString("style/geojson_style_inline.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(!result.mapDescription->geoJsonSources.empty());

    std::shared_ptr<GeoJSONVTInterface> geojsonSource = result.mapDescription->geoJsonSources.begin()->second;
    REQUIRE(geojsonSource->getMinZoom() == 0);
    REQUIRE(geojsonSource->getMaxZoom() == 25);

    REQUIRE(result.mapDescription->layers[0]->sourceMinZoom == 0);
    REQUIRE(result.mapDescription->layers[0]->sourceMaxZoom == 25);
    REQUIRE_NOTHROW(geojsonSource->getTile(0, 0, 0));
    REQUIRE_NOTHROW(geojsonSource->getTile(6, 33, 22));
    REQUIRE_THROWS(geojsonSource->getTile(26, 0, 0));
}

TEST_CASE("TestStyleParser", "[GeoJson line buffer]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "sources": {
            "default-buffer": {
              "type": "geojson",
              "maxzoom": 2,
              "data": {"type": "LineString", "coordinates": [[-170, 45], [170, 45]]}
            },
            "no-buffer": {
              "type": "geojson",
              "maxzoom": 2,
              "buffer": 0,
              "data": {"type": "LineString", "coordinates": [[-170, 45], [170, 45]]}
            }
          },
          "layers": []
        }
    )json";
    auto stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);

    const auto &bufferedLine = result.mapDescription->geoJsonSources.at("default-buffer")->getTile(1, 0, 0)
                                   .getFeatures().at(0)->coordinates.at(0);
    const auto &unbufferedLine = result.mapDescription->geoJsonSources.at("no-buffer")->getTile(1, 0, 0)
                                     .getFeatures().at(0)->coordinates.at(0);

    REQUIRE(bufferedLine.back().x == Catch::Approx(5009377.085).margin(1.0));
    REQUIRE(unbufferedLine.back().x == Catch::Approx(0.0).margin(1.0));
}

TEST_CASE("TestVectorLayer", "[GeoJson reload before style load]") {
    auto jsonString = TestData::readFileToString("style/geojson_style_inline.json");
    auto stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);

    auto source = result.mapDescription->geoJsonSources.at("wsource");
    auto layer = std::make_shared<TestVectorLayer>("test", std::optional<std::string>("style.json"),
                                                   std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);

    layer->reloadLocalDataSource("wsource", R"json(
        {
          "type": "FeatureCollection",
          "features": [
            {"type": "Feature", "geometry": {"type": "Point", "coordinates": [1.0, 1.0]}},
            {"type": "Feature", "geometry": {"type": "Point", "coordinates": [2.0, 2.0]}}
          ]
        }
    )json");
    layer->setDescription(result.mapDescription);
    layer->finishStyleLoading();

    REQUIRE(source->getTile(0, 0, 0).getFeatures().size() == 2);
}

TEST_CASE("TestStyleParser", "[GeoJson local provider]") {
    auto jsonString = TestData::readFileToString("style/geojson_style_provider.json");
    auto provider =
        std::make_shared<TestLocalDataProvider>(std::unordered_map<std::string, std::string>{{"wsource", "geojson.geojson"}});
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, provider, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(!result.mapDescription->geoJsonSources.empty());

    std::shared_ptr<GeoJSONVTInterface> geojsonSource = result.mapDescription->geoJsonSources.begin()->second;

    auto scheduler = std::make_shared<TestScheduler>();
    auto delegate =
        Actor<TestGeoJSONTileDelegate>(std::make_shared<Mailbox>(scheduler), std::make_shared<TestGeoJSONTileDelegate>());

    geojsonSource->setDelegate(delegate.weakActor<GeoJSONTileDelegate>());

    REQUIRE(!delegate.unsafe()->didLoadCalled);

    auto promise = std::make_shared<::djinni::Promise<std::shared_ptr<DataLoaderResult>>>();
    geojsonSource->waitIfNotLoaded(promise);
    promise->getFuture().wait();

    scheduler->drain();

    REQUIRE(delegate.unsafe()->didLoadCalled);

    REQUIRE(geojsonSource->getMinZoom() == 0);
    REQUIRE(geojsonSource->getMaxZoom() == 25);

    const auto &tile = geojsonSource->getTile(6, 33, 22);

    REQUIRE(!tile.getFeatures().empty());
}

TEST_CASE("TestStyleParser", "[Line dash fade and animation speed]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "s",
          "sources": {
            "wsource": {
              "type": "geojson",
              "data": {
                "type": "LineString",
                "coordinates": [[0.0, 0.0], [1.0, 1.0]]
              }
            }
          },
          "layers": [
            {
              "id": "w",
              "type": "line",
              "source": "wsource",
              "paint": {
                "line-color": "rgb(0, 0, 0)",
                "line-width": 2.0,
                "line-gap-width": 5.0,
                "line-offset": ["interpolate", ["linear"], ["zoom"], 0, -8, 10, 8],
                "line-dasharray": [1.0, 2.0],
                "line-dash-fade": 0.25,
                "line-dash-animation-speed": 1.5
              }
            }
          ]
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);

    auto layer = std::dynamic_pointer_cast<LineVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer != nullptr);

    EvaluationContext context(0, 1.0, std::make_shared<FeatureContext>(), nullptr);
    REQUIRE(layer->style.getUsedKeys().containsUsedKey(ValueKeys::ZOOM));
    REQUIRE(layer->style.getLineOffset(context) == -8.0);
    REQUIRE(layer->style.getLineOffset(EvaluationContext(10, 2.0, std::make_shared<FeatureContext>(), nullptr)) == 16.0);
    REQUIRE(layer->style.getLineOffset(EvaluationContext(5, 1.0, std::make_shared<FeatureContext>(), nullptr)) == 0.0);
    REQUIRE(layer->style.getLineGapWidth(context) == 5.0);
    REQUIRE(layer->style.getLineRenderedWidth(context) == 9.0);
    REQUIRE(layer->style.getLineDashFade(context) == 0.25);
    REQUIRE(layer->style.getLineDashAnimationSpeed(context) == 1.5);
    REQUIRE_FALSE(layer->style.isSimpleLine());
}

TEST_CASE("TestStyleParser", "[Raster-dem source and terrain]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "s",
          "sources": {
            "terrainSource": {
              "type": "raster-dem",
              "tiles": ["https://example.com/dem/{z}/{x}/{y}.png"],
              "minzoom": 2,
              "maxzoom": 12,
              "encoding": "terrarium",
              "zoomLevelScaleFactor": 1.0,
              "adaptScaleToScreen": true,
              "underzoom": true
            },
            "defaultEncodedSource": {
              "type": "raster-dem",
              "tiles": ["https://example.com/dem2/{z}/{x}/{y}.png"]
            }
          },
          "layers": [],
          "terrain": {
            "source": "terrainSource",
            "exaggeration": 1.5
          }
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->rasterDemSources.size() == 2);

    auto demSource = result.mapDescription->rasterDemSources.at("terrainSource");
    REQUIRE(demSource->vectorUrl == "https://example.com/dem/{z}/{x}/{y}.png");
    REQUIRE(demSource->minZoom == 2);
    REQUIRE(demSource->maxZoom == 12);
    REQUIRE(demSource->encoding == RasterDemEncoding::TERRARIUM);
    REQUIRE(demSource->zoomLevelScaleFactor == 1.0f);
    REQUIRE(demSource->adaptScaleToScreen == true);
    REQUIRE(demSource->underzoom == true);
    REQUIRE(!demSource->overzoom.has_value());

    // unspecified encoding defaults to "mapbox"
    auto defaultEncoded = result.mapDescription->rasterDemSources.at("defaultEncodedSource");
    REQUIRE(defaultEncoded->encoding == RasterDemEncoding::MAPBOX);

    REQUIRE(result.mapDescription->terrain != nullptr);
    REQUIRE(result.mapDescription->terrain->source == "terrainSource");
    REQUIRE(result.mapDescription->terrain->exaggeration == 1.5);
}

TEST_CASE("TestStyleParser", "[Terrain referencing unknown source]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "s",
          "sources": {},
          "layers": [],
          "terrain": {
            "source": "doesNotExist"
          }
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->terrain == nullptr);
}

TEST_CASE("TestStyleParser", "[SDF glyph URL]") {
    const std::string jsonString = R"json({
        "version": 8,
        "sources": {},
        "layers": [],
        "glyphs": "https://example.com/{fontstack}/{range}.pbf?key={key}"
    })json";

    auto stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", jsonString, nullptr, {}, stringTable, {{"key", "secret"}});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->glyphsUrl ==
            "https://example.com/{fontstack}/{range}.pbf?key=secret");
}

TEST_CASE("TestStyleParser", "[Empty SDF glyph URL]") {
    auto stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", R"json({"version":8,"sources":{},"layers":[],"glyphs":""})json",
        nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE_FALSE(result.mapDescription->glyphsUrl.has_value());
}

static bool equalSpriteSource(const SpriteSourceDescription &a, const SpriteSourceDescription &b) {
    return a.identifier == b.identifier && a.baseUrl == b.baseUrl;
};

TEST_CASE("Sprite pattern size honors pixel ratio and screen density") {
    SpriteDesc sprite{0, 0, 20, 30, 2.0f, std::nullopt, {}, {}};

    const auto packed1x = static_cast<uint32_t>(sprite.getPackedPatternSize(1.0f));
    REQUIRE((packed1x & 0xFFFF) == 10);
    REQUIRE((packed1x >> 16) == 15);

    const auto packed3x = static_cast<uint32_t>(sprite.getPackedPatternSize(3.0f));
    REQUIRE((packed3x & 0xFFFF) == 30);
    REQUIRE((packed3x >> 16) == 45);
}

TEST_CASE("Icon density snaps only within five percent of its original size", "[symbol][icon]") {
    for (const auto ppi : {132, 264, 401, 430, 457, 506, 640}) {
        const auto density = ppi / 160.0;
        CHECK(SpriteData::snappedIconDensity(density) == density);
    }
    CHECK(SpriteData::snappedIconDensity(163 / 160.0) == 1.0);
    CHECK(SpriteData::snappedIconDensity(326 / 160.0) == 2.0);
    for (const auto ppi : {458, 460, 476, 480, 505}) {
        CHECK(SpriteData::snappedIconDensity(ppi / 160.0) == 3.0);
    }
}

TEST_CASE("Perspective sprite atlas selection preserves display policy and opt-outs") {
    REQUIRE(SpriteData::preferredAtlasScale(160.0f, true, true) == 3);
    REQUIRE(SpriteData::preferredAtlasScale(300.0f, true, true) == 3);
    REQUIRE(SpriteData::preferredAtlasScale(160.0f, true, false) == 1);
    REQUIRE(SpriteData::preferredAtlasScale(264.0f, true, false) == 2);
    REQUIRE(SpriteData::preferredAtlasScale(326.0f, true, false) == 2);
    REQUIRE(SpriteData::preferredAtlasScale(460.0f, true, false) == 3);
    REQUIRE(SpriteData::preferredAtlasScale(160.0f, false, true) == 1);
    REQUIRE(SpriteData::preferredAtlasScale(460.0f, false, true) == 2);
}

TEST_CASE("Higher resolution sprite atlases preserve the pattern repeat size") {
    for (const auto density : {1.0f, 2.0f, 3.0f}) {
        SpriteDesc lowResolution{0, 0, 271, 274, 1.0f, std::nullopt, {}, {}};
        SpriteDesc highResolution{0, 0, 813, 822, 3.0f, std::nullopt, {}, {}};
        REQUIRE(lowResolution.getPackedPatternSize(density) == highResolution.getPackedPatternSize(density));
    }
}

TEST_CASE("TestStyleParser", "[Single Sprite]") {
    auto jsonString = TestData::readFileToString("style/single_sprite.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->sprites.size() == 1);

    std::vector<SpriteSourceDescription> expectedSprites = {{"default", "https://example.com/someurl"}};

    REQUIRE_THAT(result.mapDescription->sprites, Catch::Matchers::UnorderedRangeEquals(expectedSprites, equalSpriteSource));
}

TEST_CASE("TestStyleParser", "[Multi Sprite]") {
    auto jsonString = TestData::readFileToString("style/multiple_sprites.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->sprites.size() == 3);

    std::vector<SpriteSourceDescription> expectedSprites = {{"roadsigns", "https://example.com/myroadsigns"},
                                                            {"shops", "https://example2.com/someurl"},
                                                            {"default", "https://example2.com/anotherurl"}};

    REQUIRE_THAT(result.mapDescription->sprites, Catch::Matchers::UnorderedRangeEquals(expectedSprites, equalSpriteSource));
}

TEST_CASE("TestStyleParser", "[Raster texture lookup]") {
    auto jsonString = TestData::readFileToString("style/raster_texture_lookup.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);

    auto layer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer != nullptr);
    REQUIRE(layer->textureLookup.has_value());
    REQUIRE(layer->textureLookup->sprite.sheet == "ramps");
    REQUIRE(layer->textureLookup->sprite.icon == "hillshade");
    REQUIRE(layer->textureLookup->zoomMin == 5.0);
    REQUIRE(layer->textureLookup->zoomMax == 16.0);
    REQUIRE(layer->textureLookup->mode == RasterTextureLookupMode::MONO);
}

TEST_CASE("Raster layers sharing a source can choose different palette zooms", "[raster-lookup-zoom]") {
    auto style = nlohmann::json::parse(TestData::readFileToString("style/raster_texture_lookup.json"));
    auto secondLayer = style["layers"][0];
    secondLayer["id"] = "hillshade-with-tile-zoom";
    auto &lookup = secondLayer["paint"]["raster-texture-lookup"];
    bool expectClamp = false;
    SECTION("enabled") {
        lookup["clamp-to-tile-zoom"] = true;
        expectClamp = true;
    }
    SECTION("disabled") { lookup["clamp-to-tile-zoom"] = false; }
    SECTION("malformed option keeps the default palette") { lookup["clamp-to-tile-zoom"] = "true"; }
    style["layers"].push_back(secondLayer);
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", style.dump(), nullptr, {}, strings, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 2);
    for (const auto &entry : result.mapDescription->layers) {
        auto layer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(entry);
        REQUIRE(layer);
        REQUIRE(layer->textureLookup);
        const auto &palette = *layer->textureLookup;
        const bool enabled = layer->identifier == "hillshade-with-tile-zoom" && expectClamp;
        CHECK(palette.paletteZoom(10.25, 11) == (enabled ? 11.0 : 10.25));
        CHECK(palette.paletteZoom(11.5, 10) == 11.5);
        CHECK(palette.paletteZoom(11.0, 11) == 11.0);
    }
}

TEST_CASE("TestStyleParser", "[Raster texture lookup dual]") {
    auto jsonString = TestData::readFileToString("style/raster_texture_lookup_dual.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);

    auto layer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer != nullptr);
    REQUIRE(layer->textureLookup.has_value());
    REQUIRE(layer->textureLookup->sprite.sheet == "ramps");
    REQUIRE(layer->textureLookup->sprite.icon == "hillshade");
    REQUIRE(layer->textureLookup->zoomMin == 5.0);
    REQUIRE(layer->textureLookup->zoomMax == 16.0);
    REQUIRE(layer->textureLookup->mode == RasterTextureLookupMode::DUAL);
}

TEST_CASE("TestStyleParser", "[Raster texture lookup quad]") {
    auto jsonString = TestData::readFileToString("style/raster_texture_lookup_quad.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);

    auto layer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer != nullptr);
    REQUIRE(layer->textureLookup.has_value());
    REQUIRE(layer->textureLookup->sprite.sheet == "ramps");
    REQUIRE(layer->textureLookup->sprite.icon == "hillshade");
    REQUIRE(layer->textureLookup->zoomMin == 5.0);
    REQUIRE(layer->textureLookup->zoomMax == 16.0);
    REQUIRE(layer->textureLookup->mode == RasterTextureLookupMode::QUAD);
}

TEST_CASE("TestStyleParser", "[Raster texture lookup invalid mode]") {
    auto jsonString = TestData::readFileToString("style/raster_texture_lookup_invalid_mode.json");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);

    auto layer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(layer != nullptr);
    REQUIRE_FALSE(layer->textureLookup.has_value());
}

TEST_CASE("TestStyleParser", "[Raster crossfade with vector mask]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "crossfade-mask",
          "sources": {
            "raster": {
              "type": "raster",
              "tiles": ["test-data://tile/{z}/{x}/{y}"],
              "minzoom": 3,
              "maxzoom": 6,
              "numDrawPreviousLayers": 1,
              "forceDrawPreviousLayers": true,
              "crossfadeDrawPreviousLayers": true,
              "maskTiles": true
            },
            "clip": {
              "type": "geojson",
              "data": {
                "type": "Feature",
                "properties": {},
                "geometry": {
                  "type": "Polygon",
                  "coordinates": [[[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0], [0.0, 0.0]]]
                }
              }
            }
          },
          "layers": [
            {
              "id": "crossfade-raster",
              "type": "raster",
              "source": "raster",
              "mask-source": "clip",
              "mask-source-layer": "",
              "paint": {
                "raster-opacity": 1.0
              }
            },
            {
              "id": "land", "type": "raster", "source": "raster",
              "mask-source": "clip", "mask-source-layer": "", "mask-mode": "outside"
            },
            {
              "id": "detail", "type": "raster", "source": "raster", "minzoom": 5,
              "mask-source": "clip", "mask-source-layer": ""
            }
          ]
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 5);

    auto rasterLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterLayer != nullptr);
    REQUIRE(rasterLayer->source->crossfadeDrawPreviousLayers == true);
    REQUIRE(rasterLayer->source->forceDrawPreviousLayers == true);
    REQUIRE(rasterLayer->source->maskTiles == false);
    REQUIRE(rasterLayer->maskSource == "clip");
    REQUIRE(rasterLayer->maskSourceLayer == "");
    REQUIRE(rasterLayer->maskLayerIdentifier == "__raster_mask_crossfade-raster");

    auto maskLayer = std::dynamic_pointer_cast<PolygonVectorLayerDescription>(result.mapDescription->layers[1]);
    REQUIRE(maskLayer != nullptr);
    REQUIRE(maskLayer->identifier == "__raster_mask_crossfade-raster");
    REQUIRE(maskLayer->source == "clip");
    REQUIRE(maskLayer->sourceLayer == "");
    REQUIRE(maskLayer->isRasterMask);

    const auto &land = result.mapDescription->layers[2];
    REQUIRE(land->maskLayerIdentifier == rasterLayer->maskLayerIdentifier);
    REQUIRE(result.mapDescription->layers[3]->maskLayerIdentifier != rasterLayer->maskLayerIdentifier);

    // A crossfade can unhide its next draw object after the render passes were cached.
    // Exercise both a vector clip and the inverse-mask fallback used away from oceans.
    enum class Masks { Missing, Shared, Different };
    const auto masks = GENERATE(Masks::Missing, Masks::Shared, Masks::Different);
    const bool emptyMask = masks == Masks::Missing;
    rasterLayer->maskInverseRead = emptyMask;
    auto outgoing = std::make_shared<RenderObject>(nullptr);
    auto incoming = std::make_shared<RenderObject>(nullptr);
    incoming->setHidden(true);
    auto layer = std::make_shared<TestVectorLayer>("test", std::nullopt,
                                                  std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    const Tiled2dMapVersionedTileInfo tile(
        Tiled2dMapTileInfo(RectCoord(Coord(3857, 0, 1, 0), Coord(3857, 1, 0, 0)), 0, 0, 0, 5, 5), 0);
    std::shared_ptr<RasterMaskRenderObject> mask;
    std::shared_ptr<RasterMaskRenderObject> detailMask;
    if (!emptyMask) {
        auto geometry = std::make_shared<IndexedGeometryInterface>();
        mask = std::make_shared<RasterMaskRenderObject>(nullptr, nullptr, geometry);
        auto maskDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
            0, 2, std::vector<std::shared_ptr<RenderObjectInterface>>{mask}, nullptr, false, false, 0,
            RenderPassStencilOptions(), tile, *maskLayer);
        auto detailGeometry = masks == Masks::Shared ? geometry : std::make_shared<IndexedGeometryInterface>();
        detailMask = std::make_shared<RasterMaskRenderObject>(nullptr, nullptr, detailGeometry);
        auto detailMaskDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
            0, 2, std::vector<std::shared_ptr<RenderObjectInterface>>{detailMask}, nullptr, false, false, 0,
            RenderPassStencilOptions(), tile, *result.mapDescription->layers[4]);
        layer->onRenderPassUpdate("clip", false, {maskDescription, detailMaskDescription});
    }
    auto rasterDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
        1, 1, std::vector<std::shared_ptr<RenderObjectInterface>>{outgoing, incoming}, nullptr, false, false, 0,
        RenderPassStencilOptions(), tile, *rasterLayer);
    auto landObject = std::make_shared<RenderObject>(nullptr);
    auto landDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
        2, 1, std::vector<std::shared_ptr<RenderObjectInterface>>{landObject}, nullptr, false, false, 0,
        RenderPassStencilOptions(), tile, *land);
    auto detailObject = std::make_shared<RenderObject>(nullptr);
    detailObject->setHidden(true);
    auto detailDescription = std::make_shared<Tiled2dMapVectorLayer::TileRenderDescription>(
        3, 1, std::vector<std::shared_ptr<RenderObjectInterface>>{detailObject}, nullptr, false, false, 0,
        RenderPassStencilOptions(), tile, *result.mapDescription->layers[3]);
    layer->onRenderPassUpdate("raster", false, {rasterDescription, landDescription, detailDescription});
    const auto passes = layer->buildRenderPasses();
    if (!emptyMask) {
        const bool sharesMask = masks == Masks::Shared;
        REQUIRE(passes.size() == (sharesMask ? 4 : 5));
        REQUIRE(std::static_pointer_cast<RenderPass>(passes[0])->getStencilOptions().write.writeMask == StencilBits::vectorClip);
        REQUIRE(std::static_pointer_cast<RenderPass>(passes[1])->getStencilOptions().read.reference == StencilBits::vectorClip);
        const auto landStencil = std::static_pointer_cast<RenderPass>(passes[2])->getStencilOptions();
        REQUIRE(landStencil.read.readMask == StencilBits::vectorClip);
        REQUIRE(landStencil.read.reference == StencilBits::none);
        CHECK(bool(landStencil.clearAfter.clearMask & StencilBits::vectorClip) == !sharesMask);
        const auto detailStencil = std::static_pointer_cast<RenderPass>(passes.back())->getStencilOptions();
        CHECK(detailStencil.read.reference == StencilBits::vectorClip);
        CHECK(detailStencil.clearAfter.clearMask & StencilBits::vectorClip);
    }
    outgoing->setHidden(true);
    incoming->setHidden(false);

    bool incomingWillRender = false;
    for (const auto &pass : passes) {
        for (const auto &object : pass->getRenderObjects()) {
            incomingWillRender |= object == incoming && !object->isHidden();
        }
    }
    REQUIRE(incomingWillRender);

    if (masks == Masks::Shared) {
        struct Manager final : Tiled2dMapVectorSourceVectorTileDataManager {
            using Tiled2dMapVectorSourceVectorTileDataManager::Tiled2dMapVectorSourceVectorTileDataManager;
            using Tiled2dMapVectorSourceTileDataManager::tileRenderObjectsMap;
            using Tiled2dMapVectorSourceTileDataManager::tiles;
            using Tiled2dMapVectorSourceTileDataManager::tilesReady;
            using Tiled2dMapVectorSourceTileDataManager::tileStateMap;
        };
        struct MaskTile final : Tiled2dMapVectorPolygonTile {
            using Tiled2dMapVectorPolygonTile::Tiled2dMapVectorPolygonTile;
            std::shared_ptr<RasterMaskRenderObject> mask;

            bool update() override {
                mask->setHidden(true);
                return true;
            }
        };

        auto scheduler = std::make_shared<TestScheduler>();
        auto layerActor = Actor<TestVectorLayer>(std::make_shared<Mailbox>(scheduler), layer);
        auto config = std::make_shared<Epsg3857Tiled2dMapLayerConfig>("clip", "tile");
        auto detailMaskLayer = std::static_pointer_cast<PolygonVectorLayerDescription>(result.mapDescription->layers[4]);
        auto tileActor = Actor<MaskTile>(std::make_shared<Mailbox>(scheduler),
            std::weak_ptr<MapInterface>(), layer, tile, WeakActor<Tiled2dMapVectorLayerTileCallbackInterface>(),
            detailMaskLayer, config, nullptr);
        tileActor.unsafe()->mask = detailMask;
        auto manager = Actor<Manager>(std::make_shared<Mailbox>(scheduler),
            layerActor.weakActor<Tiled2dMapVectorLayer>(), result.mapDescription, config, "clip",
            WeakActor<Tiled2dMapVectorSource>(), Actor<Tiled2dMapVectorReadyManager>(), nullptr);
        manager.unsafe()->tiles[tile].emplace_back(4, detailMaskLayer->identifier, tileActor.strongActor<Tiled2dMapVectorTile>());
        manager.unsafe()->tilesReady.insert(tile);
        manager.unsafe()->tileStateMap[tile] = TileState::VISIBLE;
        manager.unsafe()->tileRenderObjectsMap[tile] = {{1, 0, {mask}}, {4, 0, {detailMask}}};

        CHECK(manager.unsafe()->update());
        manager.unsafe()->flushRenderPasses();
        const auto updatedPasses = layer->buildRenderPasses();
        REQUIRE(updatedPasses.size() == 3);
        const auto lastStencil = std::static_pointer_cast<RenderPass>(updatedPasses.back())->getStencilOptions();
        CHECK(lastStencil.clearAfter.clearMask & StencilBits::vectorClip);
    }
}

TEST_CASE("TestStyleParser", "[Raster crossfade ignores maskTile override]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "crossfade-mask-override",
          "sources": {
            "crossfade": {
              "type": "raster",
              "tiles": ["test-data://crossfade/{z}/{x}/{y}"],
              "forceDrawPreviousLayers": true,
              "crossfadeDrawPreviousLayers": true
            },
            "plain": {
              "type": "raster",
              "tiles": ["test-data://plain/{z}/{x}/{y}"],
              "tileSize": 256,
              "maskTiles": false
            }
          },
          "layers": [
            { "id": "crossfade", "type": "raster", "source": "crossfade" },
            { "id": "plain", "type": "raster", "source": "plain" }
          ]
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 2);

    auto crossfadeLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    auto plainLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[1]);
    REQUIRE(crossfadeLayer != nullptr);
    REQUIRE(plainLayer != nullptr);
    CHECK(crossfadeLayer->source->tileSize == 512);
    CHECK(plainLayer->source->tileSize == 256);

    // Layer-wide overrides as passed by integrators, e.g. to mask the tiles of all sources.
    const Tiled2dMapZoomInfoOverrides overrides(0.5f, 0, 0, true, true, true, true);
    const bool is3d = GENERATE(false, true);
    CAPTURE(is3d);

    const auto crossfadeZoomInfo = crossfadeLayer->source->getEffectiveZoomInfo(is3d, overrides);
    REQUIRE(crossfadeZoomInfo.maskTile == false);
    REQUIRE(crossfadeZoomInfo.zoomLevelScaleFactor == 0.5f);
    REQUIRE(crossfadeZoomInfo.adaptScaleToScreen == true);

    REQUIRE(plainLayer->source->getEffectiveZoomInfo(is3d, overrides).maskTile == true);
    REQUIRE(plainLayer->source->getEffectiveZoomInfo(is3d, std::nullopt).maskTile == false);
}

TEST_CASE("TestStyleParser", "[Raster tile size scales the zoom levels]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "raster-tile-size",
          "sources": {
            "default": { "type": "raster", "tiles": ["test-data://default/{z}/{x}/{y}"] },
            "small": { "type": "raster", "tiles": ["test-data://small/{z}/{x}/{y}"], "tileSize": 256 },
            "large": { "type": "raster", "tiles": ["test-data://large/{z}/{x}/{y}"], "tileSize": 1024 },
            "explicit": {
              "type": "raster",
              "tiles": ["test-data://explicit/{z}/{x}/{y}"],
              "tileSize": 256,
              "zoomLevelScaleFactor": 0.75
            }
          },
          "layers": [
            { "id": "default", "type": "raster", "source": "default" },
            { "id": "small", "type": "raster", "source": "small" },
            { "id": "large", "type": "raster", "source": "large" },
            { "id": "explicit", "type": "raster", "source": "explicit" }
          ]
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 4);
    const auto source = [&](size_t index) {
        auto layer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[index]);
        REQUIRE(layer != nullptr);
        return layer->source;
    };
    const bool is3d = GENERATE(false, true);
    CAPTURE(is3d);

    // The thresholds are calibrated for the 512 px style default: 256 px tiles select the next
    // finer level, 1024 px tiles the next coarser one.
    CHECK(source(0)->getEffectiveZoomInfo(is3d, std::nullopt).zoomLevelScaleFactor == 1.0f);
    CHECK(source(1)->getEffectiveZoomInfo(is3d, std::nullopt).zoomLevelScaleFactor == 2.0f);
    CHECK(source(2)->getEffectiveZoomInfo(is3d, std::nullopt).zoomLevelScaleFactor == 0.5f);
    // A source's own zoomLevelScaleFactor replaces the tile size scale.
    CHECK(source(3)->getEffectiveZoomInfo(is3d, std::nullopt).zoomLevelScaleFactor == 0.75f);
    // The globe's directional split removes exactly this part again.
    CHECK(source(1)->tileSizeZoomScale() == 2.0f);
    CHECK(source(2)->tileSizeZoomScale() == 0.5f);
    CHECK(source(3)->tileSizeZoomScale() == 1.0f);

    // A layer-wide override keeps the tile size relation between sources.
    const Tiled2dMapZoomInfoOverrides overrides(0.5f, 0, 0, true, true, true, true);
    CHECK(source(0)->getEffectiveZoomInfo(is3d, overrides).zoomLevelScaleFactor == 0.5f);
    CHECK(source(1)->getEffectiveZoomInfo(is3d, overrides).zoomLevelScaleFactor == 1.0f);
    // The override also replaces a source's own factor, so its tile size scale applies again.
    CHECK(source(3)->getEffectiveZoomInfo(is3d, overrides).zoomLevelScaleFactor == 1.0f);
    CHECK(source(3)->tileSizeZoomScale(true) == 2.0f);
}

TEST_CASE("TestStyleParser", "[Raster crossfade with texture lookup]") {
    const std::string jsonString = R"json(
        {
          "version": 8,
          "name": "crossfade-lookup",
          "sources": {
            "raster": {
              "type": "raster",
              "tiles": ["test-data://tile/{z}/{x}/{y}"],
              "minzoom": 3,
              "maxzoom": 6,
              "numDrawPreviousLayers": 1,
              "forceDrawPreviousLayers": true,
              "crossfadeDrawPreviousLayers": true
            }
          },
          "sprite": [
            {
              "id": "ramps",
              "url": "https://example.com/sprites/ramps"
            }
          ],
          "layers": [
            {
              "id": "crossfade-lookup",
              "type": "raster",
              "source": "raster",
              "paint": {
                "raster-texture-lookup": {
                  "sprite": "ramps:crossfade",
                  "zoom-min": 4.0,
                  "zoom-max": 5.0
                },
                "raster-opacity": 1.0
              }
            }
          ]
        }
    )json";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);

    auto rasterLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterLayer != nullptr);
    REQUIRE(rasterLayer->source->crossfadeDrawPreviousLayers == true);
    REQUIRE(rasterLayer->source->forceDrawPreviousLayers == true);
    REQUIRE(rasterLayer->textureLookup.has_value());
    REQUIRE(rasterLayer->textureLookup->sprite.sheet == "ramps");
    REQUIRE(rasterLayer->textureLookup->sprite.icon == "crossfade");
    REQUIRE(rasterLayer->textureLookup->zoomMin == 4.0);
    REQUIRE(rasterLayer->textureLookup->zoomMax == 5.0);
    REQUIRE(rasterLayer->textureLookup->mode == RasterTextureLookupMode::MONO);
}

TEST_CASE("String interpolation expressions") {
    struct TestCase {
        nlohmann::json expression;
        std::string expectedEvaluation;
        bool expectIsInterpolationString;
    };

    auto testCase = GENERATE(
        TestCase{
            .expression = "",
            .expectedEvaluation = "",
            .expectIsInterpolationString = false,
        },
        TestCase{
            .expression = "foo",
            .expectedEvaluation = "foo",
            .expectIsInterpolationString = false,
        },
        TestCase{
            .expression = "-{key1}.",
            .expectedEvaluation = "-value1.",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "{key1}.",
            .expectedEvaluation = "value1.",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "-{key1}",
            .expectedEvaluation = "-value1",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "{key1}",
            .expectedEvaluation = "value1",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "{ key1 }",
            .expectedEvaluation = "value1",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "{ key1 }{key2     }",
            .expectedEvaluation = "value1VALUE2",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "-{ key1 }:{key2}.",
            .expectedEvaluation = "-value1:VALUE2.",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "-{ keyDoesnaExist };",
            .expectedEvaluation = "-;",
            .expectIsInterpolationString = true,
        },
        // Special case of not existing key: empty string
        TestCase{
            .expression = "{ }",
            .expectedEvaluation = "",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "{}",
            .expectedEvaluation = "",
            .expectIsInterpolationString = true,
        },
        // XXX: Escaping does not really make sense, the backslash is not removed.
        TestCase{
            .expression = "f\\{{key1}o",
            .expectedEvaluation = "f\\{value1o",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "f\\{{ key1 }o",
            .expectedEvaluation = "f\\{value1o",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "f\\{ { key1 } \\}o",
            .expectedEvaluation = "f\\{ value1 \\}o",
            .expectIsInterpolationString = true,
        },
        TestCase{
            .expression = "fo\\{\\{o\\}o",
            .expectedEvaluation = "fo\\{\\{o\\}o",
            .expectIsInterpolationString = false,
        },
        // literal
        TestCase{
            .expression = {"literal", "{key1}"},
            .expectedEvaluation = "{key1}",
            .expectIsInterpolationString = false,
        });

    StringInterner stringTable = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(stringTable);
    auto value = parser.parseValue(testCase.expression);

    const bool isStringInterpolationValue = (std::dynamic_pointer_cast<StringInterpolationValue>(value) != nullptr);
    REQUIRE(isStringInterpolationValue == testCase.expectIsInterpolationString);

    auto featureContext = std::make_shared<FeatureContext>(vtzero::GeomType::POINT,
                                                           FeatureContext::mapType{
                                                               {stringTable.add("key1"), "value1"},
                                                               {stringTable.add("key2"), "VALUE2"},
                                                           },
                                                           0);
    EvaluationContext context = EvaluationContext(0, 0, featureContext, nullptr);

    auto evaluated = value->evaluate(context);
    CAPTURE(testCase.expression);
    REQUIRE(std::get<std::string>(evaluated) == testCase.expectedEvaluation);
}

TEST_CASE("MaybeGet expressions") {
    struct TestCase {
        std::string name;
        nlohmann::json expression;
        ValueVariant expectedEvaluation;
    };

    auto testCase = GENERATE(
        TestCase{
            .name = "simple string should be just a literal",
            .expression = "key1",
            .expectedEvaluation = "key1",
        },
        TestCase{
            .name = "string array should be just a string array",
            .expression = {"key1", "foo"},
            .expectedEvaluation = std::vector<std::string>{"key1", "foo"},
        },
        TestCase{
            .name = "comparison operator uses maybe-get, equal",
            .expression = {"==", "key1", "value1"},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "comparison operator uses maybe-get, not equal",
            .expression = {"==", "key1", "not_value_1"},
            .expectedEvaluation = false,
        },
        TestCase{
            .name = "comparison operator uses maybe-get both params",
            .expression = {"==", "key1", "key1"},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "comparison operator uses maybe-get only for simple strings",
            .expression = {"==", {"literal", "value1"}, "key1"},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "comparison operator uses maybe-get, unknown key evaluates to key",
            .expression = {"==", "unknown_key", "unknown_key"},
            .expectedEvaluation = true,
        });

    StringInterner stringTable = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(stringTable);
    auto value = parser.parseValue(testCase.expression);

    auto featureContext = std::make_shared<FeatureContext>(vtzero::GeomType::POINT,
                                                           FeatureContext::mapType{
                                                               {stringTable.add("key1"), "value1"},
                                                               {stringTable.add("key2"), "VALUE2"},
                                                           },
                                                           0);
    EvaluationContext context = EvaluationContext(0, 0, featureContext, nullptr);

    auto evaluated = value->evaluate(context);
    CAPTURE(testCase.name, testCase.expression);
    REQUIRE(evaluated == testCase.expectedEvaluation);
}

TEST_CASE("Step and zoom expressions") {
    struct TestCase {
        std::string name;
        nlohmann::json expression;
    };

    auto testCase = GENERATE(
        TestCase{
            .name = "step with [zoom]",
            .expression = {"step", {"zoom"}, "circle_black_lt6", 6, "circle_black_6-8", 8, "circle_black_gt8"},
        },
        TestCase{
            .name = "step with [get zoom]",
            .expression = {"step", {"get", "zoom"}, "circle_black_lt6", 6, "circle_black_6-8", 8, "circle_black_gt8"},
        },
        TestCase{
            .name = "step with [get property]",
            .expression = {"step", {"get", "property1"}, "circle_black_lt6", 6, "circle_black_6-8", 8, "circle_black_gt8"},
        });

    StringInterner stringTable = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(stringTable);
    auto value = parser.parseValue(testCase.expression);

    std::vector<std::pair<double, std::string>> testEvals{
        {5.0, "circle_black_lt6"},
        {7.0, "circle_black_6-8"},
        {9.0, "circle_black_gt8"},
    };

    CAPTURE(testCase.name, testCase.expression);

    for (auto &[evalInput, expectedOutput] : testEvals) {
        CAPTURE(evalInput);
        auto featureContext = std::make_shared<FeatureContext>(vtzero::GeomType::POINT,
                                                               FeatureContext::mapType{
                                                                   {stringTable.add("property1"), evalInput},
                                                               },
                                                               0);
        EvaluationContext context = EvaluationContext(evalInput, 0, featureContext, nullptr);

        auto evaluated = value->evaluate(context);
        REQUIRE(std::holds_alternative<std::string>(evaluated));
        REQUIRE(std::get<std::string>(evaluated) == expectedOutput);
    }
}

TEST_CASE("Match labels and in lists compare color-named strings as strings", "[style][expression]") {
    struct TestCase {
        std::string name;
        nlohmann::json expression;
        ValueVariant expectedEvaluation;
    };

    // The feature below has "color": "red" and "hex": "#f00".
    auto testCase = GENERATE(
        TestCase{
            .name = "match on a color-named label",
            .expression = {"match", {"get", "color"}, "green", 1, "red", 2, 0},
            .expectedEvaluation = int64_t(2),
        },
        TestCase{
            .name = "match on a color-named label inside a label array",
            .expression = {"match", {"get", "color"}, nlohmann::json::array({"green", "red"}), 1, "blue", 2, 0},
            .expectedEvaluation = int64_t(1),
        },
        TestCase{
            .name = "untyped match keeps its outputs as strings",
            .expression = {"match", {"get", "color"}, "green", "#3A9D5D", "red", "#D0383A", "#8A8A8A"},
            .expectedEvaluation = std::string("#D0383A"),
        },
        TestCase{
            .name = "match falls back when no color-named label equals the property",
            .expression = {"match", {"get", "color"}, "green", 1, "blue", 2, 0},
            .expectedEvaluation = int64_t(0),
        },
        TestCase{
            .name = "match does not equate different spellings of one color",
            .expression = {"match", {"get", "hex"}, "red", 1, 0},
            .expectedEvaluation = int64_t(0),
        },
        TestCase{
            .name = "match on a color literal input still finds its label",
            .expression = {"match", {"literal", "red"}, "red", 1, 0},
            .expectedEvaluation = int64_t(1),
        },
        TestCase{
            .name = "legacy in filter",
            .expression = {"in", "color", "red", "blue"},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "legacy in filter without the property's value",
            .expression = {"in", "color", "green", "blue"},
            .expectedEvaluation = false,
        },
        TestCase{
            .name = "legacy !in filter",
            .expression = {"!in", "color", "red", "blue"},
            .expectedEvaluation = false,
        },
        TestCase{
            .name = "legacy !in filter without the property's value",
            .expression = {"!in", "color", "green", "blue"},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "in expression over a literal array",
            .expression = {"in", {"get", "color"}, {"literal", nlohmann::json::array({"red", "blue"})}},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "in does not equate different spellings of one color",
            .expression = {"in", "hex", "red", "blue"},
            .expectedEvaluation = false,
        },
        TestCase{
            .name = "in on a color literal input still finds its entry",
            .expression = {"in", {"literal", "red"}, {"literal", nlohmann::json::array({"red", "blue"})}},
            .expectedEvaluation = true,
        },
        TestCase{
            .name = "zoom interpolation over matches (transposed)",
            .expression = {"interpolate", {"linear"}, {"zoom"},
                           10, {"match", {"get", "color"}, "red", 1.0, 0.0},
                           12, {"match", {"get", "color"}, "red", 3.0, 0.0}},
            .expectedEvaluation = 2.0,
        },
        TestCase{
            .name = "zoom step over matches (transposed)",
            .expression = {"step", {"zoom"},
                           {"match", {"get", "color"}, "red", 1, 0},
                           10, {"match", {"get", "color"}, "red", 5, 0}},
            .expectedEvaluation = int64_t(5),
        });

    StringInterner stringTable = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(stringTable);
    auto value = parser.parseValue(testCase.expression);
    REQUIRE(value != nullptr);

    auto featureContext = std::make_shared<FeatureContext>(vtzero::GeomType::LINESTRING,
                                                           FeatureContext::mapType{
                                                               {stringTable.add("color"), "red"},
                                                               {stringTable.add("hex"), "#f00"},
                                                           },
                                                           0);
    EvaluationContext context = EvaluationContext(11.0, 0, featureContext, nullptr);

    auto evaluated = value->evaluate(context);
    CAPTURE(testCase.name, testCase.expression);
    REQUIRE(evaluated == testCase.expectedEvaluation);
}

TEST_CASE("Color evaluation blends stops and keeps match selectors untyped", "[style][expression]") {
    using nlohmann::json;
    const auto stops = GENERATE(
        json::parse(R"(["interpolate", ["linear"], ["zoom"], 10, ["get", "start"], 14, ["get", "end"]])"),
        json::parse(R"(["interpolate", ["cubic-bezier", 0, 0, 1, 1], ["zoom"], 10, "red", 14, "blue"])"),
        json::parse(R"({"stops": [[10, "red"], [14, "blue"]]})"),
        json::parse(R"(["interpolate", ["exponential", 1], ["zoom"],
                      10, ["match", ["get", "start"], "red", "red", "green"],
                      14, ["match", ["get", "start"], "red", "blue", "green"]])"));
    const auto selector = json::parse(R"(["interpolate", ["linear"], ["zoom"], 10, "red", 14, "blue"])");
    const auto result = json::array({"coalesce", json::array({"get", "missing"}), stops});
    const auto step = json::array({"step", json::array({"zoom"}), "green", 10, result});
    const auto match = json::array({"match", selector, "red", step, "green"});
    const auto expression = json::array({"case", true, match, "green"});
    CAPTURE(expression);

    StringInterner strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    const auto value = parser.parseValue(expression);
    REQUIRE(value);

    auto feature = std::make_shared<FeatureContext>(vtzero::GeomType::LINESTRING,
                                                   FeatureContext::mapType{
                                                       {strings.add("start"), "red"},
                                                       {strings.add("end"), "blue"},
                                                   },
                                                   0);
    const EvaluationContext context(11.0, 1.0, feature, nullptr);
    CHECK(value->evaluate(context) == ValueVariant(std::string("red")));

    const auto color = value->evaluate<Color>(context);
    REQUIRE(color);
    CHECK(color->r == Catch::Approx(0.75));
    CHECK(color->g == Catch::Approx(0.0));
    CHECK(color->b == Catch::Approx(0.25));
    CHECK(color->a == Catch::Approx(1.0));

    const Color fallback(0, 0, 0, 0);
    CHECK(value->evaluateOr(context, fallback) == *color);

    const auto explicitColor = parser.parseValue(json::array({"to-color", expression}));
    REQUIRE(explicitColor);
    CHECK(explicitColor->evaluate(context) == ValueVariant(*color));
}

TEST_CASE("A parsed string literal retains its spelling across color requests", "[style][expression]") {
    auto strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    const EvaluationContext context(0, 1, nullptr, nullptr);
    const std::string text = "RGBA(255, 0, 0, 0.5)";
    for (const auto &expression : {nlohmann::json(text), nlohmann::json::array({"literal", text})}) {
        const auto value = parser.parseValue(expression);
        REQUIRE(value);
        CHECK(value->evaluate<Color>(context) == Color(1, 0, 0, 0.5));
        CHECK(value->evaluate(context) == ValueVariant(text));
        CHECK(value->evaluate<std::string>(context) == text);
        CHECK(value->clone()->evaluate<Color>(context) == Color(1, 0, 0, 0.5));
    }

    const auto invalid = parser.parseValue(nlohmann::json::array({"coalesce", "no such color", "red"}));
    REQUIRE(invalid);
    CHECK_FALSE(invalid->evaluate<Color>(context));
    CHECK(invalid->evaluate<std::string>(context) == "no such color");
}

TEST_CASE("Zoom steps return literal colors directly when requested", "[style][expression]") {
    auto strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    const auto step = parser.parseValue({"step", {"zoom"}, "#F00", 12, "blue"});
    REQUIRE(step);

    for (const double zoom : {11.0, 12.0, 13.0, 11.0}) {
        const EvaluationContext context(zoom, 1, nullptr, nullptr);
        const Color expected = zoom < 12 ? Color(1, 0, 0, 1) : Color(0, 0, 1, 1);
        CHECK(step->evaluate(context, typeid(Color)) == ValueVariant(expected));
        CHECK(step->evaluate<std::string>(context) == (zoom < 12 ? "#F00" : "blue"));
    }
}

TEST_CASE("Literal color stops preserve their strings after typed interpolation", "[style][expression]") {
    using nlohmann::json;
    const auto curve = GENERATE(json::array({"linear"}), json::array({"exponential", 2}),
                                json::array({"cubic-bezier", 0, 0, 1, 1}));
    StringInterner strings = ValueKeys::newStringInterner();
    Tiled2dMapVectorStyleParser parser(strings);
    const auto ramp = parser.parseValue(json::array({"interpolate", curve, json::array({"zoom"}),
                                                     0, "#F00", 2, "rgb(0, 0, 255)"}));
    REQUIRE(ramp);
    const EvaluationContext middle(1, 1, nullptr, nullptr);
    const auto color = ramp->evaluate<Color>(middle);
    REQUIRE(color);
    const double t = curve[0] == "exponential" ? 1.0 / 3.0 : 0.5;
    CHECK(color->r == Catch::Approx(1.0 - t));
    CHECK(color->b == Catch::Approx(t));
    CHECK(ramp->evaluate(middle) == ValueVariant(std::string(t < 0.5 ? "#F00" : "rgb(0, 0, 255)")));

    const EvaluationContext beyondLastStop(3, 1, nullptr, nullptr);
    CHECK(ramp->evaluate<Color>(beyondLastStop) == Color(0, 0, 1, 1));
    CHECK(ramp->evaluate(beyondLastStop) == ValueVariant(std::string("rgb(0, 0, 255)")));
}

TEST_CASE("Style parser reads availability regions that reach deeper than the source") {
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "src": {
          "type": "vector",
          "tiles": ["https://example.com/{z}/{x}/{y}.pbf"],
          "minzoom": 0,
          "maxzoom": 13,
          "availability": [
            { "maxzoom": 17, "bounds": [5.9, 47.9, 10.6, 45.7] }
          ]
        }
      },
      "layers": []
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->vectorSources.size() == 1);

    const auto &source = result.mapDescription->vectorSources[0];
    REQUIRE(source->availability.size() == 1);
    CHECK(source->availability[0].maxZoom == 17);
    // Same [topLeftLon, topLeftLat, bottomRightLon, bottomRightLat] order as the "bounds" key.
    CHECK(source->availability[0].bounds.topLeft.x == Catch::Approx(5.9));
    CHECK(source->availability[0].bounds.topLeft.y == Catch::Approx(47.9));
    CHECK(source->availability[0].bounds.bottomRight.x == Catch::Approx(10.6));
    CHECK(source->availability[0].bounds.bottomRight.y == Catch::Approx(45.7));

    // The pyramid has to reach the deepest region, or those levels are never selected.
    CHECK(source->getDeepestZoom() == 17);
    CHECK(source->getZoomLevels().back() == 17);
}

TEST_CASE("Style parser drops availability regions that add nothing") {
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "src": {
          "type": "vector",
          "tiles": ["https://example.com/{z}/{x}/{y}.pbf"],
          "minzoom": 0,
          "maxzoom": 14,
          "availability": [
            { "maxzoom": 14, "bounds": [5.9, 47.9, 10.6, 45.7] },
            { "maxzoom": 12, "bounds": [5.9, 47.9, 10.6, 45.7] },
            { "bounds": [5.9, 47.9, 10.6, 45.7] }
          ]
        }
      },
      "layers": []
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->vectorSources.size() == 1);

    // None reach past the source's own maxzoom, and one has no maxzoom at all.
    CHECK(result.mapDescription->vectorSources[0]->availability.empty());
    CHECK(result.mapDescription->vectorSources[0]->getDeepestZoom() == 14);
}

TEST_CASE("Style parser reads availability on raster sources too") {
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "sat": {
          "type": "raster",
          "tiles": ["https://example.com/{z}/{x}/{y}.png"],
          "minzoom": 0,
          "maxzoom": 14,
          "availability": [
            { "maxzoom": 18, "bounds": [5.9, 47.9, 10.6, 45.7] }
          ]
        }
      },
      "layers": [
        { "id": "sat", "type": "raster", "source": "sat" }
      ]
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(!result.mapDescription->layers.empty());

    auto rasterDesc = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterDesc != nullptr);
    REQUIRE(rasterDesc->source != nullptr);
    REQUIRE(rasterDesc->source->availability.size() == 1);
    CHECK(rasterDesc->source->availability[0].maxZoom == 18);
    CHECK(rasterDesc->source->getDeepestZoom() == 18);
}

TEST_CASE("A layer over a source with availability is drawn at the deeper levels too") {
    // The style layer states no zoom range of its own, so it inherits the source's. That default
    // has to follow the deepest availability region: the raster/vector tile data managers refuse to
    // draw a tile whose zoomIdentifier is outside the layer's range, so inheriting the source's
    // plain maxzoom loads the deep tiles and then renders nothing - a white map past that zoom.
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "osm": {
          "type": "raster",
          "tiles": ["https://example.com/{z}/{x}/{y}.png"],
          "minzoom": 0,
          "maxzoom": 14,
          "availability": [ { "maxzoom": 19, "bounds": [5.9, 47.9, 10.6, 45.7] } ]
        }
      },
      "layers": [ { "id": "osm", "type": "raster", "source": "osm" } ]
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(!result.mapDescription->layers.empty());

    auto rasterDesc = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterDesc != nullptr);
    CHECK(rasterDesc->maxZoom == 19);
    CHECK(rasterDesc->source->getDeepestZoom() == 19);
}

TEST_CASE("An explicit layer maxzoom still wins over the source's") {
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "osm": {
          "type": "raster",
          "tiles": ["https://example.com/{z}/{x}/{y}.png"],
          "minzoom": 0,
          "maxzoom": 14,
          "availability": [ { "maxzoom": 19, "bounds": [5.9, 47.9, 10.6, 45.7] } ]
        }
      },
      "layers": [ { "id": "osm", "type": "raster", "source": "osm", "maxzoom": 16 } ]
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    auto rasterDesc = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterDesc != nullptr);
    CHECK(rasterDesc->maxZoom == 16);
}

namespace {

/// Serves one canned body for one URL and nothing for anything else.
class SingleFileLoader : public LoaderInterface {
  public:
    SingleFileLoader(std::string url, std::string body)
        : url(std::move(url))
        , body(std::move(body)) {}

    TextureLoaderResult loadTexture(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        std::abort();
    }
    ::djinni::Future<TextureLoaderResult> loadTextureAsync(const std::string &, const std::optional<std::string> &, bool generateMipmaps, bool premultiplyAlpha) override {
        std::abort();
    }
    DataLoaderResult loadData(const std::string &requested, const std::optional<std::string> &etag) override {
        return loadDataAsync(requested, etag).get();
    }
    ::djinni::Future<DataLoaderResult> loadDataAsync(const std::string &requested,
                                                     const std::optional<std::string> &) override {
        requestedUrls.push_back(requested);
        auto promise = ::djinni::Promise<DataLoaderResult>();
        if (requested == url) {
            promise.setValue(DataLoaderResult{djinni::DataRef(body), std::nullopt, LoaderStatus::OK, std::nullopt, nullptr});
        } else {
            promise.setValue(DataLoaderResult{std::nullopt, std::nullopt, LoaderStatus::ERROR_404, "404", nullptr});
        }
        return promise.getFuture();
    }
    virtual std::optional<bool> hasCached(const std::string &url) override { return std::nullopt; }
    void cancel(const std::string &) override {}

    std::vector<std::string> requestedUrls;

  private:
    std::string url;
    std::string body;
};

/// The world present to z10, except its north-west z1 quadrant which reaches z14.
/// Bits: 10 | 01 01110 | 01 01010 | 01 01010 | 01 01010, padded to whole bytes.
std::string sampleTavBody() {
    std::vector<int> bits;
    auto put = [&](uint32_t value, int n) {
        for (int i = n - 1; i >= 0; i--) {
            bits.push_back((value >> i) & 1);
        }
    };
    put(0b10, 2);            // root is mixed
    put(0b01, 2); put(14, 5); // (0,0) deep
    put(0b01, 2); put(10, 5); // (1,0)
    put(0b01, 2); put(10, 5); // (0,1)
    put(0b01, 2); put(10, 5); // (1,1)

    std::string out = "TAV1";
    out.push_back(0);  // minZoom
    out.push_back(14); // maxZoom
    out.push_back(0);
    out.push_back(0);
    // crs: EPSG:3857, little endian, which is the scheme these synthetic tiles are in
    out.push_back(0x11);
    out.push_back(0x0F);
    out.push_back(0);
    out.push_back(0);
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t byte = 0;
        size_t n = 0;
        for (; n < 8 && i + n < bits.size(); n++) {
            byte = static_cast<uint8_t>((byte << 1) | bits[i + n]);
        }
        out.push_back(static_cast<char>(byte << (8 - n)));
    }
    return out;
}

} // namespace

TEST_CASE("Style parser loads a source's availability file") {
    const std::string tavUrl = "https://example.com/coverage.tav";
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "src": {
          "type": "vector",
          "tiles": ["https://example.com/{z}/{x}/{y}.pbf"],
          "minzoom": 0,
          "maxzoom": 10,
          "availabilityUrl": "https://example.com/coverage.tav"
        }
      },
      "layers": []
    })";

    auto loader = std::make_shared<SingleFileLoader>(tavUrl, sampleTavBody());
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {loader},
                                                                             stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->vectorSources.size() == 1);

    const auto &source = result.mapDescription->vectorSources[0];
    REQUIRE(source->availabilityIndex != nullptr);
    CHECK(source->availabilityIndex->maxZoom() == 14);
    CHECK(source->availabilityIndex->isAvailable(0, 0, 14));
    CHECK_FALSE(source->availabilityIndex->isAvailable((1 << 14) - 1, (1 << 14) - 1, 14));

    // The pyramid has to reach what the file reaches, not just the source's own maxzoom.
    CHECK(source->getDeepestZoom() == 14);
    CHECK(std::find(loader->requestedUrls.begin(), loader->requestedUrls.end(), tavUrl) != loader->requestedUrls.end());
}

TEST_CASE("Style parser reads the raster tile size from TileJSON") {
    const std::string tileJsonUrl = "https://example.com/imagery.json";
    auto loader = std::make_shared<SingleFileLoader>(
        tileJsonUrl, R"({"tilejson": "3.0.0", "tiles": ["https://example.com/imagery/{z}/{x}/{y}.png"], "tileSize": 256})");
    const bool styleOverride = GENERATE(false, true);
    CAPTURE(styleOverride);
    const std::string tileSizeEntry = styleOverride ? R"("tileSize": 1024,)" : "";
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "imagery": {
          "type": "raster",
          )" + tileSizeEntry + R"(
          "url": "https://example.com/imagery.json"
        }
      },
      "layers": [{ "id": "imagery", "type": "raster", "source": "imagery" }]
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {loader},
                                                                             stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);
    auto rasterLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterLayer != nullptr);
    CHECK(rasterLayer->source->tileSize == (styleOverride ? 1024 : 256));
}

TEST_CASE("Style parser keeps the raster tile size scale for TileJSON sources") {
    // Only inline tile sources read a zoomLevelScaleFactor, so the key must not drop the tile size scale here.
    const std::string tileJsonUrl = "https://example.com/imagery.json";
    auto loader = std::make_shared<SingleFileLoader>(
        tileJsonUrl, R"({"tilejson": "3.0.0", "tiles": ["https://example.com/imagery/{z}/{x}/{y}.png"], "tileSize": 256})");
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "imagery": { "type": "raster", "zoomLevelScaleFactor": 4, "url": "https://example.com/imagery.json" }
      },
      "layers": [{ "id": "imagery", "type": "raster", "source": "imagery" }]
    })";

    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {loader},
                                                                             stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    REQUIRE(result.mapDescription->layers.size() == 1);
    auto rasterLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterLayer != nullptr);
    CHECK(rasterLayer->source->tileSizeZoomScale() == 2.0f);
    CHECK(rasterLayer->source->getEffectiveZoomInfo(true, std::nullopt).zoomLevelScaleFactor == 2.0f);
}

TEST_CASE("Style parser ignores invalid raster tile sizes in styles and TileJSON alike") {
    const std::string invalid = GENERATE(std::string("null"), std::string("\"256\""), std::string("256.5"), std::string("0"),
                                         std::string("-256"));
    const bool fromTileJson = GENERATE(false, true);
    CAPTURE(invalid, fromTileJson);
    const std::string tileJsonUrl = "https://example.com/imagery.json";
    const std::string tileJsonSize = fromTileJson ? invalid : "256";
    auto loader = std::make_shared<SingleFileLoader>(
        tileJsonUrl, R"({"tilejson": "3.0.0", "tiles": ["https://example.com/imagery/{z}/{x}/{y}.png"], "tileSize": )" + tileJsonSize + "}");
    const std::string styleEntry = fromTileJson ? "" : R"("tileSize": )" + invalid + ",";
    const std::string jsonString = R"({
      "version": 8,
      "sources": { "imagery": { "type": "raster", )" + styleEntry + R"( "url": "https://example.com/imagery.json" } },
      "layers": [{ "id": "imagery", "type": "raster", "source": "imagery" }]
    })";
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", jsonString, nullptr, {loader}, std::make_shared<StringInterner>(ValueKeys::newStringInterner()), {});
    REQUIRE(result.mapDescription != nullptr);
    auto rasterLayer = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers.at(0));
    REQUIRE(rasterLayer != nullptr);
    // An invalid style value falls back to the TileJSON size; an invalid TileJSON value to the default.
    CHECK(rasterLayer->source->tileSize == (fromTileJson ? 512 : 256));
}

TEST_CASE("Style parser applies availability to raster-dem terrain") {
    const std::string tavUrl = "https://example.com/dem-coverage.tav";
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "dem": {
          "type": "raster-dem",
          "tiles": ["https://example.com/dem/{z}/{x}/{y}.png"],
          "encoding": "terrarium",
          "minzoom": 0,
          "maxzoom": 10,
          "availabilityUrl": "https://example.com/dem-coverage.tav"
        }
      },
      "terrain": {"source": "dem"},
      "layers": []
    })";

    auto loader = std::make_shared<SingleFileLoader>(tavUrl, sampleTavBody());
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {loader},
                                                                             stringTable, {});
    REQUIRE(result.mapDescription != nullptr);
    const auto &dem = result.mapDescription->rasterDemSources.at("dem");
    REQUIRE(dem->availabilityIndex != nullptr);
    CHECK(dem->availabilityIndex->maxZoom() == 14);
    CHECK(dem->getDeepestZoom() == 14);
    CHECK(dem->availabilityIndex->isAvailable(0, 0, 14));
    CHECK_FALSE(dem->availabilityIndex->isAvailable((1 << 14) - 1, (1 << 14) - 1, 14));
}

TEST_CASE("Style parser survives an availability file that does not load") {
    const std::string jsonString = R"({
      "version": 8,
      "sources": {
        "src": {
          "type": "raster",
          "tiles": ["https://example.com/{z}/{x}/{y}.png"],
          "minzoom": 0,
          "maxzoom": 10,
          "availabilityUrl": "https://example.com/missing.tav"
        }
      },
      "layers": [
        { "id": "src", "type": "raster", "source": "src" }
      ]
    })";

    auto loader = std::make_shared<SingleFileLoader>("https://example.com/other.tav", "irrelevant");
    std::shared_ptr<StringInterner> stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("test", jsonString, nullptr, {loader},
                                                                             stringTable, {});
    // A missing availability file costs the optimisation, not the layer.
    REQUIRE(result.mapDescription != nullptr);
    auto rasterDesc = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers[0]);
    REQUIRE(rasterDesc != nullptr);
    REQUIRE(rasterDesc->source != nullptr);
    CHECK(rasterDesc->source->availabilityIndex == nullptr);
    CHECK(rasterDesc->source->getDeepestZoom() == 10);
}

class LookupTestTextureHolder final : public TextureHolderInterface {
  public:
    int32_t getImageWidth() override { return 1; }
    int32_t getImageHeight() override { return 1; }
    int32_t getTextureWidth() override { return 1; }
    int32_t getTextureHeight() override { return 1; }
    int32_t attachToGraphics() override { return 0; }
    djinni::DataRef getRetainedTextureRgbaBytes() override { return djinni::DataRef(0); }
    djinni::DataRef getTextureRgbaBytes() override { return djinni::DataRef(size_t(0)); }
    void clearFromGraphics() override {}
};

TEST_CASE("Raster lookup sprite readiness", "[raster-lookup]") {
    auto stringTable = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto result = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString(
        "test", TestData::readFileToString("style/raster_texture_lookup.json"), nullptr, {}, stringTable, {});
    REQUIRE(result.mapDescription);
    auto raster = std::dynamic_pointer_cast<RasterVectorLayerDescription>(result.mapDescription->layers.at(0));
    REQUIRE(raster);
    auto layer = std::make_shared<TestVectorLayer>("test", std::optional<std::string>("style.json"),
                                                 std::vector<std::shared_ptr<LoaderInterface>>{}, nullptr);
    layer->setDescription(result.mapDescription);
    auto texture = std::make_shared<LookupTestTextureHolder>();
    auto spriteData = std::make_shared<SpriteData>("ramps", std::unordered_map<std::string, SpriteDesc>{});
    spriteData->sprites.emplace("hillshade", SpriteDesc{0, 0, 1, 1, 1.0f, std::nullopt, {}, {}});

    REQUIRE(layer->getSpriteReadyState() == LayerReadyState::NOT_READY);
    SECTION("Required lookup failure is terminal, including while other sheets are pending") {
        result.mapDescription->sprites.push_back({"optional", "https://example.com/optional"});
        layer->didFailSpriteData("ramps");
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::ERROR);
    }
    SECTION("Optional sprite failure remains usable") {
        raster->textureLookup.reset();
        layer->didFailSpriteData("ramps");
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::READY);
    }
    SECTION("Successful retry restores readiness") {
        layer->didFailSpriteData("ramps");
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::ERROR);
        layer->didLoadSpriteData("ramps", spriteData, texture);
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::READY);
    }
    SECTION("Loaded lookup is ready") {
        layer->didLoadSpriteData("ramps", spriteData, texture);
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::READY);
    }
    SECTION("Missing icon is a terminal error") {
        spriteData->sprites.clear();
        layer->didLoadSpriteData("ramps", spriteData, texture);
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::ERROR);
    }
    SECTION("Missing texture is a terminal error") {
        layer->didLoadSpriteData("ramps", spriteData, nullptr);
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::ERROR);
    }
    SECTION("Undeclared lookup sheet is a terminal error") {
        result.mapDescription->sprites.clear();
        REQUIRE(layer->getSpriteReadyState() == LayerReadyState::ERROR);
    }
}

TEST_CASE("Symbol text pitch alignment parses and evaluates", "[style][symbol]") {
    const auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("pitch", R"json({
        "version": 8,
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [
            {"id": "omitted", "type": "symbol", "source": "points"},
            {"id": "map", "type": "symbol", "source": "points", "layout": {"text-pitch-alignment": "map"}},
            {"id": "viewport", "type": "symbol", "source": "points", "layout": {"text-pitch-alignment": "viewport"}},
            {"id": "auto", "type": "symbol", "source": "points", "layout": {"text-pitch-alignment": "auto"}},
            {"id": "zoom", "type": "symbol", "source": "points",
             "layout": {"text-pitch-alignment": ["step", ["zoom"], "viewport", 8, "map"]}}
        ]
    })json", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    REQUIRE(parsed.mapDescription->layers.size() == 5);
    const auto context = [](double zoom) {
        return EvaluationContext(zoom, 1.0, std::make_shared<FeatureContext>(), nullptr);
    };
    const auto styleAt = [&](size_t index) -> SymbolVectorStyle & {
        return std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers[index])->style;
    };
    CHECK(styleAt(0).getTextPitchAlignment(context(5)).value == SymbolAlignment::AUTO);
    CHECK(styleAt(1).getTextPitchAlignment(context(5)).value == SymbolAlignment::MAP);
    CHECK(styleAt(2).getTextPitchAlignment(context(5)).value == SymbolAlignment::VIEWPORT);
    CHECK(styleAt(3).getTextPitchAlignment(context(5)).value == SymbolAlignment::AUTO);
    CHECK(styleAt(4).getUsedKeys().containsUsedKey(ValueKeys::ZOOM));
    CHECK(styleAt(4).getTextPitchAlignment(context(5)).value == SymbolAlignment::VIEWPORT);
    CHECK(styleAt(4).getTextPitchAlignment(context(8)).value == SymbolAlignment::MAP);

    auto cloned = parsed.mapDescription->layers[4]->clone();
    CHECK(static_cast<SymbolVectorLayerDescription *>(cloned.get())->style.getTextPitchAlignment(context(8)).value == SymbolAlignment::MAP);
}

TEST_CASE("Symbol feature-state transitions opt in at the layer", "[style][feature-state]") {
    const auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    const auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("state", R"json({
        "version": 8, "transition": {"duration": 400, "delay": 25, "easing": "linear"},
        "sources": {"points": {"type": "geojson", "data": {"type": "FeatureCollection", "features": []}}},
        "layers": [
            {"id": "plain", "type": "symbol", "source": "points"},
            {"id": "animated", "type": "symbol", "source": "points",
             "transition": {"duration": 200, "easing": "ease-in"},
             "metadata": {"keep-alive": ["boolean", ["feature-state", "pinned"], false]}},
            {"id": "fading", "type": "symbol", "source": "points",
             "transition": {"duration": 200, "easing": "ease-in"},
             "transition-feature-state": {"easing": "ease-out"}}
        ]
    })json", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    auto plain = std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers[0]);
    auto animated = std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers[1]);
    auto fading = std::static_pointer_cast<SymbolVectorLayerDescription>(parsed.mapDescription->layers[2]);
    REQUIRE_FALSE(plain->featureStateTransitions);
    REQUIRE(animated->featureStateTransitions);
    REQUIRE(fading->featureStateTransitions);
    REQUIRE(plain->style.getTransitionDuration() == 400);
    REQUIRE(plain->style.getTransitionDelay() == 25);
    REQUIRE(animated->style.getTransitionDuration() == 200);
    REQUIRE(animated->style.getTransitionDelay() == 25);
    REQUIRE(plain->style.getTransitionEasing() == InterpolatorFunction::Linear);
    REQUIRE(animated->style.getTransitionEasing() == InterpolatorFunction::EaseIn);
    REQUIRE(animated->style.getFeatureStateTransitionDuration() == 200);
    REQUIRE(animated->style.getFeatureStateTransitionDelay() == 25);
    REQUIRE(animated->style.getFeatureStateTransitionEasing() == InterpolatorFunction::EaseIn);
    REQUIRE(fading->style.getTransitionDuration() == 200);
    REQUIRE(fading->style.getTransitionEasing() == InterpolatorFunction::EaseIn);
    REQUIRE(fading->style.getFeatureStateTransitionDuration() == 200);
    REQUIRE(fading->style.getFeatureStateTransitionDelay() == 25);
    REQUIRE(fading->style.getFeatureStateTransitionEasing() == InterpolatorFunction::EaseOut);
    REQUIRE(animated->keepAlive);
    REQUIRE(animated->getUsedKeys().featureStateKeys.contains(strings->add("pinned")));
    auto clone = animated->clone();
    REQUIRE(static_cast<SymbolVectorLayerDescription *>(clone.get())->featureStateTransitions);
    REQUIRE(static_cast<SymbolVectorLayerDescription *>(clone.get())->keepAlive);
}

TEST_CASE("Retained symbols distinguish replacement source data from identical decoded features", "[symbol][feature-state]") {
    auto strings = ValueKeys::newStringInterner();
    const auto nameKey = strings.add("name");
    const RectCoord bounds(Coord(4326, 7, 47, 0), Coord(4326, 8, 46, 0));
    const auto makeFeature = [&](double x, const std::string &name) -> Tiled2dMapVectorTileInfo::FeatureTuple {
        auto context = std::make_shared<FeatureContext>(vtzero::GeomType::POINT,
            FeatureContext::mapType{{nameKey, name}}, 42);
        auto geometry = std::make_shared<GeoJsonGeometry>(context,
            std::vector<std::vector<Coord>>{{Coord(4326, x, 46.5, 0)}}, std::vector<std::vector<std::vector<Coord>>>{});
        return {context, std::make_shared<VectorTileGeometryHandler>(geometry, bounds, nullptr)};
    };
    const auto original = makeFeature(7.5, "Peak");
    Tiled2dMapVectorSymbolState retained(nullptr,
        Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), 1), original, 0, nullptr);
    REQUIRE(retained.hasSameFeatureData(original));
    REQUIRE(retained.hasSameFeatureData(makeFeature(7.5, "Peak")));
    REQUIRE_FALSE(retained.hasSameFeatureData(makeFeature(7.6, "Peak")));
    REQUIRE_FALSE(retained.hasSameFeatureData(makeFeature(7.5, "Renamed")));
}
