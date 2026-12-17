#include "MapScene.h"
#include "MapCallbackInterface.h"
#include "MapReadyCallbackInterface.h"
#include "CoordinateSystemFactory.h"
#include "SimpleLayerInterface.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/TestScheduler.h"

#include <stdexcept>
#include <chrono>
#include <future>
#include <thread>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>

namespace {
class ReadinessLayer final : public SimpleLayerInterface {
public:
    LayerReadyState state = LayerReadyState::READY;
    int queries = 0;
    LayerReadyState isReadyToRenderOffscreen() override { ++queries; return state; }
};

class ReadyCallback final : public MapReadyCallbackInterface {
public:
    std::vector<LayerReadyState> states;
    std::function<void()> onUpdate;
    void stateDidUpdate(LayerReadyState state) override {
        states.push_back(state);
        if (onUpdate) onUpdate();
    }
};

class FrameCallback final : public MapCallbackInterface {
public:
    int requests = 0;
    void invalidate() override { ++requests; }
    void onMapResumed() override {}
};
}

TEST_CASE("Map readiness observer reports frame transitions only while registered", "[map-scene][map-readiness]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    std::shared_ptr<MapInterface> map = std::make_shared<MapScene>(
        scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    auto frames = std::make_shared<FrameCallback>();
    map->setCallbackHandler(frames);
    auto first = std::make_shared<ReadinessLayer>();
    auto second = std::make_shared<ReadinessLayer>();
    map->addLayer(first);
    map->addLayer(second);
    scheduler->drain();
    map->resume();
    map->prepare();
    CHECK(first->queries == 0);
    CHECK(second->queries == 0);

    auto callback = std::make_shared<ReadyCallback>();
    map->resetIsInvalidated();
    const auto previousRequests = frames->requests;
    map->setReadyStateListener(callback);
    CHECK(frames->requests == previousRequests + 1);
    CHECK(callback->states.empty());
    map->prepare();
    CHECK(callback->states == std::vector{LayerReadyState::READY});
    map->prepare();
    CHECK(callback->states.size() == 1);
    second->state = LayerReadyState::NOT_READY;
    map->prepare();
    CHECK(callback->states == std::vector{LayerReadyState::READY, LayerReadyState::NOT_READY});
    const auto loadingRequests = frames->requests;
    map->prepare();
    CHECK(callback->states.size() == 2);
    CHECK(frames->requests == loadingRequests);
    second->state = LayerReadyState::ERROR;
    map->prepare();
    CHECK(callback->states.back() == LayerReadyState::ERROR);
    second->state = LayerReadyState::READY;
    map->prepare();
    CHECK(callback->states.back() == LayerReadyState::READY);
    CHECK(callback->states.size() == 4);

    auto replacement = std::make_shared<ReadyCallback>();
    map->setReadyStateListener(replacement);
    map->prepare();
    CHECK(replacement->states == std::vector{LayerReadyState::READY});
    CHECK(callback->states.size() == 4);
    map->setReadyStateListener(nullptr);
    const auto previousQueries = first->queries;
    map->prepare();
    CHECK(first->queries == previousQueries);
    CHECK(replacement->states.size() == 1);
    map->destroy();
}

TEST_CASE("Map readiness callbacks run on the prepare thread without holding the layer lock", "[map-scene][map-readiness]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    auto map = std::make_shared<MapScene>(
        scene, MapConfig(CoordinateSystemFactory::getEpsg3857System()), scheduler, 160, false);
    map->resume();
    auto callback = std::make_shared<ReadyCallback>();
    std::thread::id deliveryThread;
    std::promise<void> queriedLayers;
    auto queryFinished = queriedLayers.get_future();
    std::thread query;
    bool lockReleased = false;
    callback->onUpdate = [&] {
        deliveryThread = std::this_thread::get_id();
        query = std::thread([&] { map->getLayers(); queriedLayers.set_value(); });
        lockReleased = queryFinished.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
        map->setReadyStateListener(nullptr);
    };
    map->setReadyStateListener(callback);
    std::thread render([&] { map->prepare(); });
    const auto prepareThread = render.get_id();
    render.join();
    query.join();
    CHECK(deliveryThread == prepareThread);
    CHECK(lockReleased);
    CHECK(callback->states == std::vector{LayerReadyState::READY});
    map->prepare();
    CHECK(callback->states.size() == 1);
    map->destroy();
}

TEST_CASE("Map layer operations reject null arguments before queuing changes", "[map-scene]") {
    auto scheduler = std::make_shared<TestScheduler>();
    auto scene = SceneInterface::create(nullptr, nullptr, std::make_shared<CameraTestRenderingContext>());
    std::shared_ptr<MapInterface> map = std::make_shared<MapScene>(
        scene, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()), scheduler, 62, true);
    auto layer = std::make_shared<SimpleLayerInterface>();
    map->addLayer(layer);
    scheduler->drain();
    const std::vector<std::shared_ptr<LayerInterface>> expectedLayers{layer};
    REQUIRE(map->getLayers() == expectedLayers);

    SECTION("addLayer") {
        REQUIRE_THROWS_MATCHES(map->addLayer(nullptr), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::addLayer: layer must not be null"));
    }
    SECTION("insertLayerAt with an occupied or empty index") {
        const auto index = GENERATE(0, 1);
        REQUIRE_THROWS_MATCHES(map->insertLayerAt(nullptr, index), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::insertLayerAt: layer must not be null"));
    }
    SECTION("insertLayerAbove null layer") {
        REQUIRE_THROWS_MATCHES(map->insertLayerAbove(nullptr, layer), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::insertLayerAbove: layer must not be null"));
    }
    SECTION("insertLayerAbove null anchor") {
        REQUIRE_THROWS_MATCHES(map->insertLayerAbove(layer, nullptr), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::insertLayerAbove: above must not be null"));
    }
    SECTION("insertLayerBelow null layer") {
        REQUIRE_THROWS_MATCHES(map->insertLayerBelow(nullptr, layer), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::insertLayerBelow: layer must not be null"));
    }
    SECTION("insertLayerBelow null anchor") {
        REQUIRE_THROWS_MATCHES(map->insertLayerBelow(layer, nullptr), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::insertLayerBelow: below must not be null"));
    }
    SECTION("removeLayer") {
        REQUIRE_THROWS_MATCHES(map->removeLayer(nullptr), std::invalid_argument,
                               Catch::Matchers::Message("MapInterface::removeLayer: layer must not be null"));
    }

    REQUIRE(map->getLayers() == expectedLayers);
    REQUIRE_NOTHROW(scheduler->drain());
    REQUIRE(map->getLayers() == expectedLayers);
    map->destroy();
}
