#include "MapInterface.h"
#include "MapConfig.h"
#include "CoordinateSystemFactory.h"
#include "SimpleLayerInterface.h"
#include "MapReadyCallbackInterface.h"
#include "SchedulerInterface.h"
#include "TaskInterface.h"
#include "helper/CameraTestRenderingContext.h"
#include "helper/LoadingNetworkMonitor.h"
#include <catch2/catch_test_macros.hpp>

namespace {
class ImmediateScheduler final : public SchedulerInterface {
public:
    void addTask(const std::shared_ptr<TaskInterface> &task) override { task->run(); }
    void addTasks(const std::vector<std::shared_ptr<TaskInterface>> &tasks) override { for (const auto &task : tasks) addTask(task); }
    void removeTask(const std::string &) override {}
    void clear() override {}
    void pause() override {}
    void resume() override {}
    void destroy() override {}
    bool hasSeparateGraphicsInvocation() override { return true; }
    bool runGraphicsTasks() override { return false; }
    void setSchedulerGraphicsTaskCallbacks(const std::shared_ptr<SchedulerGraphicsTaskCallbacks> &) override {}
};

class RetainingLayer final : public SimpleLayerInterface {
public:
    std::shared_ptr<MapInterface> map;
    bool removed = false;
    void onAdded(const std::shared_ptr<MapInterface> &value, int32_t) override { map = value; }
    void onRemoved() override { removed = true; }
};

class ReadyCallback final : public MapReadyCallbackInterface {
public:
    LayerReadyState state = LayerReadyState::NOT_READY;
    void stateDidUpdate(LayerReadyState value) override { state = value; }
};
}

TEST_CASE("Ungrouped layers do not retain their owning scene", "[map][lifecycle]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto map = MapInterface::create(nullptr, nullptr, context,
        MapConfig(CoordinateSystemFactory::getEpsg3857System()), std::make_shared<ImmediateScheduler>(), 160, false);
    const std::weak_ptr<MapInterface> owner = map;
    auto layer = std::make_shared<RetainingLayer>();
    map->addLayer(layer);
    REQUIRE(layer->map);
    CHECK(layer->map->getRenderingContext() == context);
    CHECK(layer->map->getLayers().size() == 1);
    auto liveCallback = std::make_shared<ReadyCallback>();
    layer->map->setReadyStateListener(liveCallback);
    map->resume();
    map->prepare();
    CHECK(liveCallback->state == LayerReadyState::READY);
    layer->map->setReadyStateListener(nullptr);
    auto monitor = std::make_shared<LoadingNetworkMonitor>();
    layer->map->setNetworkMonitor(monitor);
    CHECK(map->getNetworkMonitor() == monitor);
    CHECK(layer->map->getNetworkMonitor() == monitor);
    layer->map->setNetworkMonitor(nullptr);
    CHECK_FALSE(map->getNetworkMonitor());
    map->setNetworkMonitor(monitor);
    CHECK(layer->map->getNetworkMonitor() == monitor);

    SECTION("Releasing the external owner releases the scene") { map.reset(); }
    SECTION("Explicit teardown still removes the layer") {
        map->destroy();
        CHECK(layer->removed);
        map.reset();
    }
    REQUIRE(owner.expired());
    layer->map->setNetworkMonitor(monitor);
    CHECK_FALSE(layer->map->getNetworkMonitor());
    CHECK_FALSE(layer->map->getRenderingContext());
    CHECK_FALSE(layer->map->getCamera());
    CHECK_FALSE(layer->map->getScheduler());
    CHECK(layer->map->getLayers().empty());
    auto expiredCallback = std::make_shared<ReadyCallback>();
    layer->map->setReadyStateListener(expiredCallback);
    CHECK(expiredCallback->state == LayerReadyState::ERROR);
    REQUIRE_NOTHROW(layer->map->setReadyStateListener(nullptr));
    CHECK_FALSE(layer->map->getNeedsCompute());
    CHECK_FALSE(layer->map->is3d());
    layer->map->invalidate();
    layer->map->prepare();
    layer->map->destroy();
    auto callback = std::make_shared<ReadyCallback>();
    layer->map->drawReadyFrame(RectCoord(Coord(4326, 0, 0, 0), Coord(4326, 1, 1, 0)), 0, 1, callback);
    CHECK(callback->state == LayerReadyState::ERROR);
}
