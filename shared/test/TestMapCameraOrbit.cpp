#include "CoordinateSystemFactory.h"
#include "MapCamera3dInterface.h"
#include "MapCamera3d.h"
#include "MapCameraInterface.h"
#include "MapCameraOrbitAccess.h"
#include "MapCameraOrbitMath.h"
#include "MapCameraListenerInterface.h"
#include "MapConfig.h"
#include "MapInterface.h"
#include "SchedulerInterface.h"
#include "helper/CameraTestRenderingContext.h"
#include <catch2/catch_approx.hpp>
#include <cmath>
#include <future>
#include <thread>

namespace {
struct OrbitInteractionCount final : MapCameraListenerInterface {
    int interactions = 0;
    void onVisibleBoundsChanged(const RectCoord &, double) override {}
    void onRotationChanged(float) override {}
    void onMapInteraction() override { ++interactions; }
    void onCameraChange(const std::vector<float> &, const std::vector<float> &, const Vec3D &, float, float, float,
                        float, float, const Coord &, float) override {}
};
class OrbitScheduler final : public SchedulerInterface {
public:
    void addTask(const std::shared_ptr<TaskInterface> &) override {}
    void addTasks(const std::vector<std::shared_ptr<TaskInterface>> &) override {}
    void removeTask(const std::string &) override {}
    void clear() override {}
    void pause() override {}
    void resume() override {}
    void destroy() override {}
    bool hasSeparateGraphicsInvocation() override { return false; }
    bool runGraphicsTasks() override { return false; }
    void setSchedulerGraphicsTaskCallbacks(const std::shared_ptr<SchedulerGraphicsTaskCallbacks> &) override {}
};
class OrbitAnimationGate final : public MapCamera3d {
public:
    using MapCamera3d::MapCamera3d;
    std::unique_lock<std::recursive_mutex> holdAnimation() { return std::unique_lock(animationMutex); }
};
struct NativeOrbitFixture {
    std::shared_ptr<CameraTestRenderingContext> context = std::make_shared<CameraTestRenderingContext>();
    std::shared_ptr<MapInterface> map;
    std::shared_ptr<MapCameraInterface> camera;
    std::shared_ptr<MapCamera3dInterface> camera3d;
    std::shared_ptr<MapCameraOrbitAccess> orbit;
    NativeOrbitFixture() {
        context->setViewportSize({1000, 800});
        map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                   std::make_shared<OrbitScheduler>(), 160, true);
        camera = map->getCamera(); camera3d = camera->asMapCamera3d();
        camera->setMinZoom(123456.789); camera->setMaxZoom(12.345);
        camera3d->setPitchLimits(10, 70); camera3d->setPitch(40);
        camera->moveToCenterPositionZoom({4326, 8.55, 46.8, 2200}, 1000, false);
        camera->setRotation(25, false);
        map->resume();
        orbit = MapCameraOrbitAccess::fromCamera(camera3d);
    }
};
}

TEST_CASE("Native orbit reports user interaction only for successful gesture writes", "[camera][orbit-native]") {
    NativeOrbitFixture f;
    auto observer = std::make_shared<OrbitInteractionCount>();
    f.camera->addListener(observer);
    auto state = *f.orbit->captureOrbitState();
    const auto initial = state;
    REQUIRE(f.orbit->applyOrbitState(state, "native-orbit-test", initial));
    REQUIRE(observer->interactions == 0);
    const auto owned = state;
    f.orbit->adjustOrbitState(state, 20, 0, 1);
    REQUIRE(f.orbit->applyOrbitState(state, "native-orbit-test", owned, true));
    REQUIRE(observer->interactions == 1);
    auto stale = state;
    stale.rotationDegrees += 10;
    REQUIRE_FALSE(f.orbit->applyOrbitState(stale, "native-orbit-test", owned, true));
    REQUIRE(observer->interactions == 1);
}

TEST_CASE("Native fixed-pivot orbit uses native bounds without replacing their precision", "[camera][orbit-native]") {
    NativeOrbitFixture f;
    REQUIRE(f.orbit);
    auto state = f.orbit->captureOrbitState(); REQUIRE(state);
    const auto focus = state->focus;
    auto expected = *state;
    f.orbit->adjustOrbitState(*state, -45, 900, 1e9);
    CHECK(state->zoom == f.camera->getMaxZoom()); CHECK(state->pitchDegrees == 70);
    REQUIRE(f.orbit->applyOrbitState(*state, "native-orbit-test", expected));
    CHECK(f.camera->getMinZoom() == 123456.789); CHECK(f.camera->getMaxZoom() == 12.345);
    CHECK(f.orbit->ownsOrbitState("native-orbit-test", *state));
    CHECK(state->focus.x == focus.x); CHECK(state->focus.y == focus.y); CHECK(state->focus.z == focus.z);
    const auto pixel = f.camera->screenPosFromCoord(focus);
    CHECK(pixel.x == Catch::Approx(500).margin(1)); CHECK(pixel.y == Catch::Approx(400).margin(1));
    expected = *state;
    f.orbit->adjustOrbitState(*state, 0, -900, 1e-9);
    CHECK(state->zoom == f.camera->getMinZoom()); CHECK(state->pitchDegrees == 10);
    REQUIRE(f.orbit->applyOrbitState(*state, "native-orbit-test", expected));
    f.camera->setMaxZoom(500); f.camera3d->setPitchLimits(20, 60);
    CHECK(f.orbit->ownsOrbitState("native-orbit-test", *state));
    CHECK(f.orbit->constrainOrbitState(*state));
    CHECK(state->pitchDegrees == 20);
}

TEST_CASE("Native orbit queues preserve pitch policy and cannot overwrite pose or frozen cameras", "[camera][orbit-native]") {
    NativeOrbitFixture f;
    f.camera3d->setPitchLimits(std::nullopt, std::nullopt);
    auto state = *f.orbit->captureOrbitState();
    auto expected = state;
    const auto pitch = state.pitchDegrees;
    f.orbit->adjustOrbitState(state, 15, 1000, 2);
    CHECK(state.pitchDegrees == pitch);
    REQUIRE(f.orbit->applyOrbitState(state, "native-orbit-test", expected));
    const auto held = state;
    expected = state;
    f.orbit->adjustOrbitState(state, NAN, 0, 1);
    f.orbit->adjustOrbitState(state, 0, 0, 0);
    CHECK(state.zoom == held.zoom); CHECK(state.rotationDegrees == held.rotationDegrees);
    f.camera3d->setPoseCamera(state.focus, 10, -20, 0, 50);
    CHECK_FALSE(f.orbit->captureOrbitState());
    CHECK_FALSE(f.orbit->applyOrbitState(state, "native-orbit-test", expected));
    CHECK(f.camera3d->isPoseCameraActive());
    f.camera3d->clearPoseCamera(); f.camera->freeze(true);
    CHECK_FALSE(f.orbit->applyOrbitState(state, "native-orbit-test", expected));
}

TEST_CASE("Native orbit capture preserves precision and yields to external movement", "[camera][orbit-native]") {
    NativeOrbitFixture f;
    auto state = *f.orbit->captureOrbitState();
    const auto expected = state;
    state.rotationDegrees = -70; state.pitchDegrees = 55; state.zoom = 789.123456;
    REQUIRE(f.orbit->applyOrbitState(state, "native-orbit-test", expected));
    const auto actual = *f.orbit->captureOrbitState();
    CHECK(actual.zoom == state.zoom); CHECK(actual.pitchDegrees == state.pitchDegrees);
    CHECK(std::remainder(actual.rotationDegrees - state.rotationDegrees, 360) == Catch::Approx(0).margin(1e-9));
    f.camera->moveToCenterPosition({4326, 7.4, 47.2, 0}, false);
    CHECK_FALSE(f.orbit->ownsOrbitState("native-orbit-test", state));
}

TEST_CASE("Native projection and metre planning share inverse zoom conversion", "[camera][orbit-native]") {
    for (double ppi : {160., 326., 460.}) for (double width : {320., 1000., 2400.})
        for (double distance : {1., 50., 10000., 500000.}) {
            const auto zoom = MapCameraOrbitMath::zoomForDistance(distance, width, ppi);
            CHECK(MapCameraOrbitMath::distanceForZoom(zoom, width, ppi) == Catch::Approx(distance).epsilon(1e-12));
        }
}

TEST_CASE("Native orbit rejects stale captures after camera takeover", "[camera][orbit-native]") {
    for (int takeover = 0; takeover < 6; ++takeover) {
        NativeOrbitFixture f;
        const auto expected = *f.orbit->captureOrbitState();
        auto candidate = expected;
        candidate.rotationDegrees += 20;
        std::vector<float> matrix(16, 0); matrix[0] = matrix[5] = matrix[10] = matrix[15] = 1;
        if (takeover == 0) f.camera->moveToCenterPosition({4326, 7.4, 47.2, 0}, false);
        if (takeover == 1) f.camera3d->setPoseCamera(expected.focus, 10, -20, 0, 50);
        if (takeover == 2) f.camera3d->setCustomViewMatrix(matrix);
        if (takeover == 3) f.camera3d->setCustomProjectionMatrix(matrix);
        if (takeover == 4) f.camera->freeze(true);
        if (takeover == 5) {
            auto foreign = expected; foreign.rotationDegrees += 50;
            REQUIRE(f.orbit->applyOrbitState(foreign, "foreign-orbit", expected));
        }
        const auto before = f.orbit->captureOrbitState();
        const auto key = f.camera3d->getCameraConfig().key;
        CHECK_FALSE(f.orbit->applyOrbitState(candidate, "stale-orbit", expected));
        CHECK(f.camera3d->getCameraConfig().key == key);
        if (takeover == 1) { CHECK(f.camera3d->isPoseCameraActive()); f.camera3d->clearPoseCamera(); }
        if (takeover == 2) f.camera3d->clearCustomViewMatrix();
        if (takeover == 3) f.camera3d->clearCustomProjectionMatrix();
        if (takeover == 4) f.camera->freeze(false);
        const auto after = *f.orbit->captureOrbitState();
        const auto &held = before ? *before : expected;
        CHECK(after.focus.x == held.focus.x);
        CHECK(after.zoom == held.zoom);
        CHECK(after.rotationDegrees == held.rotationDegrees);
    }
}

TEST_CASE("Native orbit blocked behind animation work yields to pose takeover", "[camera][orbit-native]") {
    NativeOrbitFixture f;
    auto camera = std::make_shared<OrbitAnimationGate>(f.map, 160);
    camera->moveToCenterPositionZoom({4326, 8.55, 46.8, 2200}, 1000, false);
    const auto expected = *camera->captureOrbitState();
    auto candidate = expected; candidate.rotationDegrees += 45; candidate.zoom *= 2;
    auto animation = camera->holdAnimation();
    std::promise<void> attempted;
    auto ready = attempted.get_future();
    bool applied = true;
    std::thread worker([&] {
        attempted.set_value();
        applied = camera->applyOrbitState(candidate, "stale-orbit", expected);
    });
    ready.wait();
    // apply cannot pass the animation gate; tracking owns the camera before
    // the pending native write can proceed. There is no timing-based sleep.
    camera->setPoseCamera(expected.focus, 10, -20, 0, 50);
    animation.unlock();
    worker.join();
    CHECK_FALSE(applied);
    CHECK(camera->isPoseCameraActive());
    CHECK(camera->getCameraConfig().key == expected.ownerKey);
    camera->clearPoseCamera();
    const auto actual = *camera->captureOrbitState();
    CHECK(actual.zoom == expected.zoom);
    CHECK(actual.rotationDegrees == expected.rotationDegrees);
}

TEST_CASE("Native orbit respects disabled rotation without disabling pitch or zoom", "[camera][orbit-native][orbit-review-followup]") {
    NativeOrbitFixture f;
    auto state = *f.orbit->captureOrbitState();
    const auto before = state;
    f.camera->setRotationEnabled(false);
    f.orbit->adjustOrbitState(state, 30, 5, 2);
    REQUIRE(state.rotationDegrees == before.rotationDegrees);
    REQUIRE(state.pitchDegrees == before.pitchDegrees + 5);
    REQUIRE(state.zoom == before.zoom / 2);
    f.camera->setRotationEnabled(true);
    f.orbit->adjustOrbitState(state, 30, 0, 1);
    REQUIRE(state.rotationDegrees == before.rotationDegrees + 30);
}

TEST_CASE("Native orbit constrains retained focus to current geographic bounds", "[camera][orbit-native][orbit-review-followup]") {
    NativeOrbitFixture f;
    auto saved = *f.orbit->captureOrbitState();
    f.camera->setBounds({{4326, 8.6, 46.7, 0}, {4326, 8.8, 46.5, 0}});
    const auto corrected = *f.orbit->captureOrbitState();
    REQUIRE(f.orbit->constrainOrbitState(saved));
    REQUIRE(saved.focus.x == corrected.focus.x);
    REQUIRE(saved.focus.y == corrected.focus.y);
    REQUIRE(f.orbit->applyOrbitState(saved, "bounds-review", corrected));
    REQUIRE(f.orbit->ownsOrbitState("bounds-review", saved));
}

TEST_CASE("Native orbit accepts live bounds correction without accepting later movement", "[camera][orbit-native][orbit-review-followup]") {
    NativeOrbitFixture f;
    auto state = *f.orbit->captureOrbitState();
    REQUIRE(f.orbit->applyOrbitState(state, "bounds-review", state));
    const auto owned = state;
    f.camera->setBounds({{4326, 8.6, 46.7, 0}, {4326, 8.8, 46.5, 0}});
    REQUIRE(f.orbit->ownsOrbitState("bounds-review", owned));
    f.camera->moveToCenterPosition({4326, 8.7, 46.6, 2200}, false);
    REQUIRE_FALSE(f.orbit->ownsOrbitState("bounds-review", owned));
}
