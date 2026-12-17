#include "Tiled2dMapVectorSourceSymbolDataManager.h"
#include "CoordinateSystemFactory.h"
#include "FeatureInfoValueFactory.h"
#include "MapScene.h"
#include "Tiled2dMapVectorLayerParserHelper.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/LoadingLayerTestAccess.h"
#include "helper/LoadingTestLoader.h"
#include "helper/TestScheduler.h"
#include <catch2/catch_test_macros.hpp>

struct SymbolTileHandoffTest {
    VectorMapDescription style{"", {}, {}, {}, {}, false, std::nullopt};
    Tiled2dMapVectorSourceSymbolDataManager manager{{}, std::make_shared<VectorMapDescription>(style), nullptr,
                                                   "base", {}, {}, nullptr, nullptr};

    Tiled2dMapVersionedTileInfo tile(int x, int zoom, size_t version = 1) {
        const double width = 1.0 / (1 << zoom);
        RectCoord bounds(Coord(3857, x * width, width, 0), Coord(3857, (x + 1) * width, 0, 0));
        return {{bounds, x, 0, 0, zoom, zoom}, version};
    }

    SymbolGroupReadiness &group(const Tiled2dMapVersionedTileInfo &tile, const std::string &layer = "names") {
        return std::get<0>(manager.tileSymbolGroupMap[tile].layers[layer]);
    }

    void prepare(std::initializer_list<Tiled2dMapVersionedTileInfo> visible,
                std::initializer_list<Tiled2dMapVersionedTileInfo> cached = {}) {
        manager.requestedTileStates.clear();
        for (const auto &tile : visible) {
            manager.requestedTileStates.emplace(tile, TileState::VISIBLE);
            manager.tileSymbolGroupMap.try_emplace(tile);
        }
        for (const auto &tile : cached) manager.requestedTileStates.emplace(tile, TileState::CACHED);
        manager.symbolTilesDirty = true;
        REQUIRE(manager.prepareSymbolTileHandoff());
    }

    void uploadAndPublish() {
        for (auto &[tile, symbols] : manager.tileSymbolGroupMap) {
            for (auto &[layer, groups] : symbols.layers) std::get<0>(groups).needsPlacementUpload = false;
        }
        manager.publishSymbolTileHandoff();
    }

    void select(std::initializer_list<Tiled2dMapVersionedTileInfo> visible,
                std::initializer_list<Tiled2dMapVersionedTileInfo> cached = {}) {
        prepare(visible, cached);
        uploadAndPublish();
    }

    void seedLabels(Tiled2dMapVectorSourceSymbolDataManager &symbols, const Tiled2dMapVersionedTileInfo &id,
                    const Tiled2dMapVectorTileInfo::FeatureMap &features) {
        auto &cached = symbols.tileSymbolGroupMap[id];
        cached.features = features;
        auto &readiness = std::get<0>(cached.layers["labels"]);
        readiness.graphicsReady = readiness.displayed = true;
        symbols.requestedTileStates[id] = TileState::VISIBLE;
    }

    auto rebuiltGroup(Tiled2dMapVectorSourceSymbolDataManager &symbols, const Tiled2dMapVersionedTileInfo &id) {
        return std::get<1>(symbols.tileSymbolGroupMap.at(id).layers.at("labels")).at(0).unsafe();
    }

    void updateRetained(Tiled2dMapVectorSourceSymbolDataManager &symbols) {
        symbols.updateSymbolStates(0);
    }

    void evict(Tiled2dMapVectorSourceSymbolDataManager &symbols, const Tiled2dMapVersionedTileInfo &id) {
        REQUIRE(symbols.symbolStates.size() == 1);
        symbols.tileSymbolGroupMap.erase(id);
        symbols.requestedTileStates.erase(id);
        symbols.symbolStatesDirty = true;
    }

    bool retained(const Tiled2dMapVersionedTileInfo &tile) const { return manager.tileSymbolGroupMap.contains(tile); }
};

TEST_CASE_METHOD(SymbolTileHandoffTest, "Visible labels bridge only unfinished overlapping replacements", "[symbol-handoff]") {
    const auto parent = tile(0, 1), left = tile(0, 2), right = tile(1, 2), neighbor = tile(2, 2);
    group(parent).graphicsReady = true;
    select({parent});
    REQUIRE(group(parent).displayed);

    group(left).graphicsReady = true;
    group(right).addPendingGroups(1);
    group(neighbor).graphicsReady = true;
    group(left, "shops").graphicsReady = true;
    select({left, right, neighbor});
    CHECK(group(parent).displayed);
    CHECK_FALSE(group(left).displayed);
    CHECK(group(neighbor).displayed);
    CHECK(group(left, "shops").displayed);

    SECTION("the last ready child retires the parent") {
        group(right).finishInitializingGroup();
        group(right).graphicsReady = true;
        select({left, right, neighbor});
        CHECK_FALSE(retained(parent));
        CHECK(group(left).displayed);
        CHECK(group(right).displayed);
    }
    SECTION("outgoing labels remain published until all incoming placements are uploaded") {
        group(right).finishInitializingGroup();
        group(right).graphicsReady = true;
        prepare({left, right, neighbor});
        CHECK(group(left).selected);
        CHECK(group(right).selected);
        CHECK(group(parent).displayed);
        CHECK_FALSE(group(left).displayed);

        group(left).needsPlacementUpload = false;
        manager.publishSymbolTileHandoff();
        CHECK(manager.hasPendingSymbolTileHandoff());
        CHECK(group(parent).displayed);
        CHECK_FALSE(group(left).displayed);
        CHECK_FALSE(group(right).displayed);

        uploadAndPublish();
        CHECK_FALSE(retained(parent));
        CHECK(group(left).displayed);
        CHECK(group(right).displayed);
        CHECK_FALSE(manager.hasPendingSymbolTileHandoff());
    }
    SECTION("a superseded zoom never becomes a fallback") {
        const auto newest = tile(0, 3);
        group(newest).addPendingGroups(1);
        select({newest});
        CHECK(group(parent).displayed);
        CHECK_FALSE(retained(right));
        CHECK_FALSE(retained(left));
        select({});
        CHECK_FALSE(retained(parent));
    }
    SECTION("a loaded tile with no labels retires the old version") {
        const auto empty = tile(0, 1, 2);
        select({empty});
        CHECK_FALSE(retained(parent));
        CHECK(retained(empty));
    }
}

TEST_CASE_METHOD(SymbolTileHandoffTest, "Cached children bridge a zoom out until the parent can draw", "[symbol-handoff]") {
    const auto left = tile(0, 2), right = tile(1, 2), parent = tile(0, 1);
    group(left).graphicsReady = group(right).graphicsReady = true;
    select({left, right});
    group(parent).addPendingGroups(1);
    select({parent}, {left, right});
    CHECK(group(left).displayed);
    CHECK(group(right).displayed);
    CHECK_FALSE(group(parent).displayed);

    group(parent).finishInitializingGroup();
    group(parent).graphicsReady = true;
    select({parent}, {left, right});
    CHECK_FALSE(group(left).displayed);
    CHECK_FALSE(group(right).displayed);
    CHECK(group(parent).displayed);
}

TEST_CASE_METHOD(SymbolTileHandoffTest, "Global text changes request new glyphs for cached symbol tiles", "[symbol-language-refresh]") {
    // Stop each group at glyph preloading so the headless test needs no graphics backend.
    struct GlyphLoader final : LoadingTestLoader {
        std::vector<djinni::Promise<DataLoaderResult>> pending;
        djinni::Future<DataLoaderResult> loadDataAsync(const std::string &url, const std::optional<std::string> &) override {
            requests.push_back(url);
            return pending.emplace_back().getFuture();
        }
    };
    auto loader = std::make_shared<GlyphLoader>();
    auto strings = std::make_shared<StringInterner>(ValueKeys::newStringInterner());
    auto parsed = Tiled2dMapVectorLayerParserHelper::parseStyleJsonFromString("names", R"({
        "version":8,"glyphs":"glyphs/{fontstack}/{range}",
        "sources":{"base":{"type":"vector","tiles":["tile/{z}/{x}/{y}"]}},
        "layers":[{"id":"labels","source":"base","source-layer":"places","type":"symbol",
                   "metadata":{"keep-alive":["has","keep"]},
                   "layout":{"text-font":["Test"],"text-field":["coalesce",["get-first",["concat","name_",["global-state","languages"]]],["get","name"]]}}]
    })", nullptr, {}, strings, {});
    REQUIRE(parsed.mapDescription);
    auto layer = std::make_shared<Tiled2dMapVectorLayer>("names", parsed.mapDescription, strings,
        std::vector<std::shared_ptr<LoaderInterface>>{loader}, nullptr);
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    layer->onAdded(map, 0);
    scheduler->drainUntil(0);
    layer->resume();
    scheduler->drainUntil(0);
    auto symbols = LoadingLayerTestAccess::symbolManager(*layer, "base");
    auto features = std::make_shared<Tiled2dMapVectorTileInfo::FeatureMap::element_type>();
    auto places = std::make_shared<std::vector<Tiled2dMapVectorTileInfo::FeatureTuple>>();
    const FeatureContext::mapType properties{{strings->add("name_de"), std::string("Köln")},
                                              {strings->add("name_ru"), std::string("Москва")},
                                              {strings->add("name"), std::string("中")}};
    for (uint64_t id = 1; id <= 100; ++id) {
        places->emplace_back(std::make_shared<FeatureContext>(vtzero::GeomType::POINT, properties, id), nullptr);
    }
    std::get<0>(places->front())->propertiesMap.emplace_back(strings->add("keep"), true);
    (*features)["places"] = places;
    const auto id = tile(0, 1);
    seedLabels(*symbols, id, features);

    const auto german = FeatureInfoValueFactory::createListString({"de", "ru"});
    layer->setGlobalState({{"languages", german}});
    scheduler->drainUntil(0);
    const auto germanGroup = rebuiltGroup(*symbols, id);
    REQUIRE_FALSE(loader->requests.empty());
    REQUIRE(loader->requests.back() == "glyphs/Test/0-255");

    layer->setGlobalState({{"languages", german}, {"theme", FeatureInfoValueFactory::createString("dark")}});
    scheduler->drainUntil(0);
    CHECK(rebuiltGroup(*symbols, id) == germanGroup);

    const auto russian = FeatureInfoValueFactory::createListString({"ru", "de"});
    SECTION("requested tile") {
        layer->setGlobalState({{"languages", russian}});
        scheduler->drainUntil(0);
        CHECK(rebuiltGroup(*symbols, id) != germanGroup);
    }
    SECTION("kept-alive label after its original tile was evicted") {
        updateRetained(*symbols);
        scheduler->drainUntil(0);
        evict(*symbols, id);
        layer->setGlobalState({{"languages", russian}});
        scheduler->drainUntil(0);
        updateRetained(*symbols);
        scheduler->drainUntil(0);
    }
    REQUIRE(loader->requests.back() == "glyphs/Test/1024-1279");

    layer->setGlobalState({});
    scheduler->drainUntil(0);
    updateRetained(*symbols);
    scheduler->drainUntil(0);
    REQUIRE(loader->requests.back() == "glyphs/Test/19968-20223");
    layer->onRemoved();
    for (auto &pending : loader->pending) pending.setValue({std::nullopt, std::nullopt, LoaderStatus::ERROR_404, std::nullopt, nullptr});
}
