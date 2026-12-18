#include "Camera3dConfig.h"
#include "Camera3dConfigFactory.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <thread>

TEST_CASE("Globe camera config adapts its closest zoom") {
    static constexpr float farthestZoom = 200000000.0f;
    static constexpr float peakZoom = 46000000.0f;

    const auto closestZoom = GENERATE(100000.0f, 200.0f);
    const auto config = Camera3dConfigFactory::getGlobeConfig(closestZoom);
    const auto expectedPeakStop = (farthestZoom - peakZoom) / (farthestZoom - closestZoom);

    REQUIRE(config.key == "globe_config");
    REQUIRE(config.allowUserInteraction);
    REQUIRE_FALSE(config.rotationSpeed.has_value());
    REQUIRE(config.animationDurationMs == 300);
    REQUIRE(config.minZoom == farthestZoom);
    REQUIRE(config.maxZoom == closestZoom);

    REQUIRE(config.pitchInterpolationValues.stops.size() == 3);
    CHECK(config.pitchInterpolationValues.stops[0].stop == 0.0f);
    CHECK(config.pitchInterpolationValues.stops[0].value == 0.0f);
    CHECK(config.pitchInterpolationValues.stops[1].stop == Catch::Approx(expectedPeakStop));
    CHECK(config.pitchInterpolationValues.stops[1].value == 25.0f);
    CHECK(config.pitchInterpolationValues.stops[2].stop == 1.0f);
    CHECK(config.pitchInterpolationValues.stops[2].value == 0.0f);

    REQUIRE(config.verticalDisplacementInterpolationValues.stops.size() == 3);
    CHECK(config.verticalDisplacementInterpolationValues.stops[0].value == 0.0f);
    CHECK(config.verticalDisplacementInterpolationValues.stops[1].stop == Catch::Approx(expectedPeakStop));
    CHECK(config.verticalDisplacementInterpolationValues.stops[1].value == 0.3f);
    CHECK(config.verticalDisplacementInterpolationValues.stops[2].value == 0.0f);
}

#include "CoordinateSystemFactory.h"
#include "MapCamera3dInterface.h"
#include "CameraInterface.h"
#include "MapCamera3d.h"
#include "Tiled2dMapElevationProvider.h"
#include "MapCameraInterface.h"
#include "MapCameraListenerInterface.h"
#include "MapConfig.h"
#include "MapInterface.h"
#include "SchedulerInterface.h"
#include "helper/CameraTestRenderingContext.h"
#include "CoordinateSystemIdentifiers.h"
#include "TextureHolderInterface.h"
#include "Tiled2dMapRasterTileInfo.h"
#include "VectorSet.h"
#include "Vec3DHelper.h"

namespace {
struct OrbitTestScheduler final : SchedulerInterface {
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
struct OrbitTileListener final : MapCameraListenerInterface {
    std::vector<float> view, projection;
    float horizontalFov = 0;
    float focusPointAltitude = 0;
    int notifications = 0;
    void onVisibleBoundsChanged(const RectCoord &, double) override {}
    void onRotationChanged(float) override {}
    void onMapInteraction() override {}
    void onCameraChange(const std::vector<float> &v, const std::vector<float> &p, const Vec3D &, float, float fov, float, float,
                        float altitude, const Coord &, float) override {
        view = v;
        projection = p;
        horizontalFov = fov;
        focusPointAltitude = altitude;
        ++notifications;
    }
};
}

TEST_CASE("Camera render snapshots retain the pixel scale of their published frame", "[camera][line][terrain]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    REQUIRE(camera);
    CHECK_FALSE(camera->getRenderState());

    camera->moveToCenterPositionZoom(Coord(4326, 7.657, 45.976, 0), 10000000, false);
    const auto first = camera->getRenderState();
    REQUIRE(first);
    CHECK(first->viewProjectionMatrix == camera->getVpMatrix());
    CHECK(first->origin == camera->getOrigin());
    CHECK(first->scalingFactor == camera->getScalingFactor());
    CHECK(first->scalingFactor > 0);
    CHECK(first->viewportSize == context->getViewportSize());

    camera->moveToCenterPositionZoom(Coord(4326, 11.747, 46.66, 0), 20000000, false);
    const auto next = camera->getRenderState();
    REQUIRE(next);
    CHECK(next->viewProjectionMatrix == camera->getVpMatrix());
    CHECK(next->origin == camera->getOrigin());
    CHECK(next->scalingFactor == camera->getScalingFactor());
    CHECK(next->origin != first->origin);
    CHECK(next->viewProjectionMatrix != first->viewProjectionMatrix);
    CHECK(next->scalingFactor == Catch::Approx(first->scalingFactor * 2));

    // A context resize can precede the camera's next matrix publication.
    context->setViewportSize({1600, 900});
    const auto pendingResize = camera->getRenderState();
    REQUIRE(pendingResize);
    CHECK(pendingResize->viewportSize == next->viewportSize);
    CHECK(pendingResize->viewProjectionMatrix == next->viewProjectionMatrix);
    camera->viewportSizeChanged();
    const auto resized = camera->getRenderState();
    REQUIRE(resized);
    CHECK(resized->viewportSize == context->getViewportSize());
    CHECK(resized->viewProjectionMatrix != next->viewProjectionMatrix);
}

TEST_CASE("Orbit zoom approaches the focus without narrowing the field of view", "[camera][orbit]") {
    const auto pitch = GENERATE(0.0f, 60.0f, 85.0f);
    const auto viewport = GENERATE(Vec2I(1179, 2556), Vec2I(1600, 900));
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize(viewport);
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    // Depth-rendered geometry needs the close camera even without a DEM provider.
    std::dynamic_pointer_cast<MapCamera3d>(camera)->setDepthRenderingRequired(listener.get(), true);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, pitch}, {1, pitch}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    const Coord focus(4326, 8, 46, 0);
    double previousDistance = 0;
    for (double zoom : {10000.0, 5000.0, 2500.0}) {
        CAPTURE(pitch, viewport.x, viewport.y, zoom);
        camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, zoom, focus);
        camera->update();
        camera->notifyListenerBoundsChange();
        const auto eye = camera->getLastCameraPosition();
        REQUIRE(eye.has_value());
        // With a sea-level focus, the camera origin is the focus itself.
        const double distanceMeters = std::hypot(eye->x, eye->y, eye->z) * 6378137.0;
        CHECK(distanceMeters > 0);
        CHECK(distanceMeters < 10000);
        if (previousDistance > 0) {
            CHECK(distanceMeters == Catch::Approx(previousDistance / 2).epsilon(1e-5));
        }
        previousDistance = distanceMeters;
        CHECK(listener->horizontalFov == Catch::Approx(42.0));
        const auto screenFocus = camera->screenPosFromCoord(focus);
        CHECK(screenFocus.x == Catch::Approx(viewport.x / 2.0).margin(0.1));
        CHECK(screenFocus.y == Catch::Approx(viewport.y / 2.0).margin(0.1));
        const auto vp = camera->getLastVpMatrix();
        REQUIRE(vp.has_value());
        // Markers in front of, at and behind the focus must remain inside the
        // clipping volume and preserve front-to-back depth ordering.
        REQUIRE(listener->projection.size() == 16);
        double previousDepth = -1;
        for (double fraction : {0.5, 1.0, 2.0}) {
            const double distance = distanceMeters / 6378137.0 * fraction;
            const double depth = (-listener->projection[10] * distance + listener->projection[14]) / distance;
            CHECK(depth > 0);
            CHECK(depth < 1);
            CHECK(depth > previousDepth);
            previousDepth = depth;
        }
        for (float value : *vp) {
            CHECK(std::isfinite(value));
        }
    }
}

TEST_CASE("Camera interaction config blocks gestures without freezing programmatic changes", "[camera][interaction]") {
    const bool pose = GENERATE(false, true);
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1200, 900});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    camera->setCameraConfig(config, std::nullopt, 5000, Coord(4326, 8, 46, 0));
    camera->setPitchLimits(0, 80);
    camera->setPitch(30);
    if (pose) camera->setPoseCamera({4326, 8, 46, 1000}, 10, -30, 0, 55);
    const Vec2F touch(600, 450);
    REQUIRE(camera->onTouchDown(touch));
    config = camera->getCameraConfig();
    config.allowUserInteraction = false;
    camera->setCameraConfig(config, std::nullopt, std::nullopt, std::nullopt);
    const auto center = camera->getCenterPosition();
    const auto zoom = camera->getZoom();
    const auto pitch = camera->getPitch();
    CHECK_FALSE(camera->onTouchDown(touch));
    CHECK_FALSE(camera->onMove({30, 20}, true, false));
    CHECK_FALSE(camera->onMove({0, 20}, true, true));
    CHECK_FALSE(camera->onMoveComplete());
    CHECK_FALSE(camera->onOneFingerDoubleClickMoveComplete());
    CHECK_FALSE(camera->onDoubleClick(touch));
    CHECK_FALSE(camera->onTwoFingerClick({500, 450}, {700, 450}));
    CHECK_FALSE(camera->onTwoFingerMove({{500, 450}, {700, 450}}, {{450, 450}, {750, 450}}));
    CHECK_FALSE(camera->onTwoFingerMoveComplete());
    CHECK_FALSE(camera->onScroll(touch, 25));
    CHECK_FALSE(camera->isTiltGestureEnabled());
    camera->applyTiltGesture(20);
    CHECK(camera->getCenterPosition() == center);
    CHECK(camera->getZoom() == zoom);
    CHECK(camera->getPitch() == pitch);
    camera->setZoom(zoom / 2, false);
    CHECK(camera->getZoom() < zoom);
    config.allowUserInteraction = true;
    camera->setCameraConfig(config, std::nullopt, std::nullopt, std::nullopt);
    REQUIRE(camera->onTouchDown(touch));
    CHECK(camera->onMove({30, 20}, true, false));
    CHECK(camera->onScroll(touch, 25));
    CHECK(camera->onTwoFingerMove({{500, 450}, {700, 450}}, {{450, 450}, {750, 450}}));
    CHECK(camera->isTiltGestureEnabled() == !pose);
}

TEST_CASE("Custom orbit lenses preserve zoom scale and a vertical FOV across aspect ratios", "[camera][orbit][lens]") {
    const auto fov = GENERATE(1.0f, 20.0f, 45.0f, 75.0f, 120.0f);
    const auto viewport = GENERATE(Vec2I(1179, 2556), Vec2I(1600, 900));
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize(viewport);
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto orbit = camera->asMapCamera3d();
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 0}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}});
    const Coord focus(4326, 8, 46, 0);
    orbit->setCameraConfig(config, std::nullopt, 5000, focus);
    const auto defaultProjection = listener->projection;
    REQUIRE_FALSE(orbit->getVerticalFieldOfView());
    const auto before = listener->notifications;
    orbit->setVerticalFieldOfView(fov);
    REQUIRE(listener->notifications > before);
    REQUIRE(orbit->getVerticalFieldOfView() == fov);
    REQUIRE(listener->projection.size() == 16);
    const double aspect = double(viewport.x) / viewport.y;
    const double tangent = std::tan(fov * M_PI / 360.0);
    CHECK(listener->projection[5] == Catch::Approx(1 / tangent));
    CHECK(listener->projection[0] == Catch::Approx(1 / (tangent * aspect)));
    CHECK(listener->horizontalFov == Catch::Approx(2 * std::atan(tangent * aspect) * 180 / M_PI));
    CHECK(camera->getZoom() == 5000);
    const auto pixel = camera->screenPosFromCoord(focus);
    CHECK(pixel.x == Catch::Approx(viewport.x / 2.0).margin(0.1));
    CHECK(pixel.y == Catch::Approx(viewport.y / 2.0).margin(0.1));
    const auto eye = camera->getLastCameraPosition();
    REQUIRE(eye);
    const auto expectedDistance = 5000 * viewport.y / (160 / 0.0254) / 2 / tangent;
    CHECK(std::hypot(eye->x, eye->y, eye->z) * 6378137 == Catch::Approx(expectedDistance).epsilon(1e-5));
    for (float invalid : {0.0f, 121.0f, INFINITY, NAN}) {
        orbit->setVerticalFieldOfView(invalid);
        CHECK(orbit->getVerticalFieldOfView() == fov);
    }
    orbit->setCameraConfig(config, std::nullopt, std::nullopt, std::nullopt);
    CHECK(orbit->getVerticalFieldOfView() == fov);
    context->setViewportSize({viewport.y, viewport.x});
    camera->asCameraInterface()->viewportSizeChanged();
    CHECK(listener->projection[5] == Catch::Approx(1 / tangent));
    context->setViewportSize(viewport);
    camera->asCameraInterface()->viewportSizeChanged();
    orbit->setVerticalFieldOfView(std::nullopt);
    CHECK_FALSE(orbit->getVerticalFieldOfView());
    CHECK(listener->projection == defaultProjection);
}

TEST_CASE("Orbit lens settings do not replace pose or custom optics", "[camera][lens]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1200, 900});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto orbit = camera->asMapCamera3d();
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    orbit->setPoseCamera({4326, 8, 46, 1000}, 10, -30, 0, 55);
    const auto poseProjection = listener->projection;
    const auto poseHorizontalFov = listener->horizontalFov;
    orbit->setVerticalFieldOfView(20);
    CHECK(listener->projection == poseProjection);
    CHECK(listener->horizontalFov == poseHorizontalFov);
    orbit->clearPoseCamera();
    orbit->setCustomProjectionMatrix(poseProjection);
    const auto customProjection = listener->projection;
    orbit->setVerticalFieldOfView(75);
    // Automatic clipping may change with the orbit eye, but calibrated lens coefficients stay intact.
    CHECK(listener->projection[0] == customProjection[0]);
    CHECK(listener->projection[5] == customProjection[5]);
}

TEST_CASE("Orbit changes notify tile listeners with current matrices", "[camera]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({800, 1000});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    camera->update(); // Warm the matrix cache as an earlier rendered frame would.
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    SECTION("Immediate configuration") {
        auto config = Camera3dConfigFactory::getGlobeConfig(200);
        camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 10000, Coord(4326, 8, 46, 1500));
    }
    SECTION("Immediate rotation") {
        camera->setRotation(75, false);
    }
    REQUIRE(listener->notifications > 0);
    const auto view = listener->view, projection = listener->projection;
    camera->update();
    camera->notifyListenerBoundsChange();
    CHECK(view == listener->view);
    CHECK(projection == listener->projection);
}

TEST_CASE("Orbit distance limit follows depth usage independently of elevation", "[camera][orbit]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto camera3d = camera->asMapCamera3d();
    auto concrete = std::dynamic_pointer_cast<MapCamera3d>(camera);
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    camera3d->setCameraConfig(config, std::nullopt, 5000, Coord(4326, 8, 46, 0));
    auto checkLimit = [&](bool limited) {
        camera->update();
        const auto eye = camera->getLastCameraPosition();
        REQUIRE(eye.has_value());
        const double distance = std::hypot(eye->x, eye->y, eye->z);
        if (limited) {
            CHECK(distance == Catch::Approx(1.05));
            CHECK(listener->horizontalFov < 1.0);
        } else {
            CHECK(distance * 6378137.0 < 10000);
            CHECK(listener->horizontalFov == Catch::Approx(42.0));
        }
    };
    checkLimit(true);
    auto first = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                               RasterDemEncoding::TERRARIUM);
    auto second = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                RasterDemEncoding::TERRARIUM);
    // Elevation used only for height queries/clearance must not change projection policy.
    concrete->setTerrainElevationProvider(first);
    checkLimit(true);
    concrete->clearTerrainElevationProvider(first);
    const auto notifications = listener->notifications;
    concrete->setDepthRenderingRequired(first.get(), true);
    CHECK(listener->notifications == notifications); // Picked up on the regular update.
    checkLimit(false);
    concrete->setDepthRenderingRequired(second.get(), true);
    concrete->setDepthRenderingRequired(first.get(), true); // Idempotent per owner.
    concrete->setDepthRenderingRequired(first.get(), false);
    checkLimit(false);
    concrete->setDepthRenderingRequired(second.get(), false);
    checkLimit(true);
    concrete->setDepthRenderingRequired(first.get(), true);
    checkLimit(false);
    concrete->setDepthRenderingRequired(first.get(), false);
    checkLimit(true);

    // At globe scale the minimum is inactive, so requesting depth is neutral.
    camera3d->setCameraConfig(config, std::nullopt, 200000000, Coord(4326, 8, 46, 0));
    const auto globeMatrix = camera->getLastVpMatrix();
    concrete->setDepthRenderingRequired(first.get(), true);
    camera->update();
    CHECK(camera->getLastVpMatrix() == globeMatrix);

    // Depth usage must not alter the Pose projection.
    camera3d->setPoseCamera(Coord(4326, 8, 46, 300), 0, -35, 0, 60);
    const auto poseMatrix = camera->getLastVpMatrix();
    concrete->setDepthRenderingRequired(first.get(), false);
    camera->update();
    CHECK(camera->getLastVpMatrix() == poseMatrix);
    concrete->setDepthRenderingRequired(first.get(), true);
    camera->update();
    CHECK(camera->getLastVpMatrix() == poseMatrix);
    camera3d->clearPoseCamera();
    camera3d->setCameraConfig(config, std::nullopt, 5000, Coord(4326, 8, 46, 0));
    checkLimit(false);
}

namespace {
class ClearanceTestTextureHolder final : public TextureHolderInterface {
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
}

TEST_CASE("Orbit focus rests on the terrain and keeps the eye above it at every pitch", "[camera][orbit]") {
    // A valley floor at 1116 m with the focus given at sea level: the focus is lifted onto the
    // terrain, so the zoom-derived eye starts above the valley floor instead of below it.
    const auto pitch = GENERATE(0.0f, 30.0f, 60.0f, 85.0f);
    constexpr double earthRadiusMeters = 6378137.0;
    constexpr double terrainMeters = 1116.0;
    constexpr double clearanceMeters = 20.0;
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto concrete = std::dynamic_pointer_cast<MapCamera3d>(camera);
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    concrete->setDepthRenderingRequired(listener.get(), true);

    auto provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::TERRARIUM);
    auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{static_cast<float>(terrainMeters / earthRadiusMeters)}, 1, 1});
    const RectCoord world(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0.0),
                          Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, -90.0, 0.0));
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(world, 0, 0, 0, 0, 0), 1),
                                          std::make_shared<ClearanceTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    concrete->setTerrainElevationProvider(provider);

    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, pitch}, {1, pitch}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    const Coord focus(4326, 8.036, 46.624, 0);
    camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 1500, focus);
    camera->update();
    camera->notifyListenerBoundsChange();

    const auto eye = camera->getLastCameraPosition();
    REQUIRE(eye.has_value());
    // The camera origin is the sea-level focus point; the eye altitude follows from the radius.
    const double lo = (focus.x - 180.0) * M_PI / 180.0;
    const double la = (focus.y - 90.0) * M_PI / 180.0;
    const Vec3D focusUnit(std::sin(la) * std::cos(lo), std::cos(la), -std::sin(la) * std::sin(lo));
    const double radius = std::hypot(focusUnit.x + eye->x, focusUnit.y + eye->y, focusUnit.z + eye->z);
    const double eyeAltitudeMeters = (radius - 1.0) * earthRadiusMeters;
    CAPTURE(pitch, eyeAltitudeMeters);
    CHECK(eyeAltitudeMeters >= terrainMeters + clearanceMeters - 1.0);
    // The focus on the valley floor stays framed at every pitch.
    const auto screenFocus = camera->screenPosFromCoord(Coord(focus.systemIdentifier, focus.x, focus.y, terrainMeters));
    CHECK(screenFocus.x == Catch::Approx(1179 / 2.0).margin(0.1));
    CHECK(screenFocus.y == Catch::Approx(2556 / 2.0).margin(0.1));
    CHECK(listener->horizontalFov == Catch::Approx(42.0));
}

TEST_CASE("Orbit clearance holds the eye still when zooming further into terrain", "[camera][orbit]") {
    // The focus rests on an uneven slope that rises steeply behind the camera. Once the
    // clearance pushes the eye back, smaller zooms must resolve to the same eye; a zoom-dependent
    // eye makes further zooming in look like zooming out.
    constexpr double earthRadiusMeters = 6378137.0;
    constexpr double clearanceMeters = 20.0;
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto concrete = std::dynamic_pointer_cast<MapCamera3d>(camera);
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    concrete->setDepthRenderingRequired(listener.get(), true);

    auto provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::TERRARIUM);
    // Rows run from north to south; the camera looks north, so the eye moves south when pushed back.
    std::vector<float> rows;
    for (const double meters : {500.0, 520.0, 950.0, 1000.0, 1800.0, 1900.0, 2000.0, 2050.0}) {
        rows.push_back(static_cast<float>(meters / earthRadiusMeters));
    }
    auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{rows, 1, static_cast<int>(rows.size())});
    const RectCoord slope(Coord(CoordinateSystemIdentifiers::EPSG4326(), 7.9, 46.66, 0.0),
                          Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.2, 46.60, 0.0));
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(slope, 0, 0, 0, 0, 0), 1),
                                          std::make_shared<ClearanceTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    concrete->setTerrainElevationProvider(provider);

    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    const Coord focus(4326, 8.036, 46.634, 0);
    const double lo = (focus.x - 180.0) * M_PI / 180.0;
    const double la = (focus.y - 90.0) * M_PI / 180.0;
    const Vec3D focusUnit(std::sin(la) * std::cos(lo), std::cos(la), -std::sin(la) * std::sin(lo));

    std::optional<Vec3D> firstEye;
    for (const double zoom : {600.0, 450.0, 300.0, 200.0}) {
        camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, zoom, focus);
        camera->update();
        const auto eye = camera->getLastCameraPosition();
        REQUIRE(eye.has_value());
        const Vec3D eyeUnit(focusUnit.x + eye->x, focusUnit.y + eye->y, focusUnit.z + eye->z);
        const double radius = std::hypot(eyeUnit.x, eyeUnit.y, eyeUnit.z);
        const double eyeLatitude = 90.0 - std::acos(eyeUnit.y / radius) * 180.0 / M_PI;
        const double sinLa = std::sin((eyeLatitude - 90.0) * M_PI / 180.0);
        const double eyeLongitude = std::atan2(-eyeUnit.z / sinLa, eyeUnit.x / sinLa) * 180.0 / M_PI + 180.0;
        const auto terrain = provider->sampleElevations({Coord(4326, eyeLongitude, eyeLatitude, 0)});
        REQUIRE(std::isfinite(terrain.front()));
        const double eyeAltitudeMeters = (radius - 1.0) * earthRadiusMeters;
        CAPTURE(zoom, eyeAltitudeMeters, terrain.front());
        CHECK(eyeAltitudeMeters >= terrain.front() + clearanceMeters - 0.5);
        CHECK(eyeAltitudeMeters <= terrain.front() + clearanceMeters + 0.5);
        if (!firstEye) {
            firstEye = *eye;
        } else {
            CHECK(Vec3DHelper::distance(*firstEye, *eye) * earthRadiusMeters < 0.5);
        }
    }
}

TEST_CASE("Depth transitions notify stationary tile listeners on the next update", "[camera][orbit]") {
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto concrete = std::dynamic_pointer_cast<MapCamera3d>(camera);
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 5000, Coord(4326, 8, 46, 0));
    camera->update();
    const auto limitedView = listener->view;
    const auto limitedProjection = listener->projection;
    const int before = listener->notifications;
    int firstOwner = 0, secondOwner = 0;

    concrete->setDepthRenderingRequired(&firstOwner, true);
    concrete->setDepthRenderingRequired(&firstOwner, true);
    concrete->setDepthRenderingRequired(&secondOwner, true);
    CHECK(listener->notifications == before); // No synchronous callback while attaching/updating a layer.
    camera->update();
    CHECK(listener->notifications == before + 1);
    CHECK(listener->horizontalFov == Catch::Approx(42.0));
    CHECK(listener->view != limitedView);
    CHECK(listener->projection != limitedProjection);
    camera->update();
    CHECK(listener->notifications == before + 1);

    concrete->setDepthRenderingRequired(&firstOwner, false);
    camera->update();
    CHECK(listener->notifications == before + 1); // Another owner still requires depth.
    concrete->setDepthRenderingRequired(&secondOwner, false);
    camera->update();
    CHECK(listener->notifications == before + 2);
    CHECK(listener->view == limitedView);
    CHECK(listener->projection == limitedProjection);
    camera->update();
    CHECK(listener->notifications == before + 2);

    // Multiple transitions before a frame are coalesced and publish the final matrices.
    concrete->setDepthRenderingRequired(&firstOwner, true);
    concrete->setDepthRenderingRequired(&firstOwner, false);
    concrete->setDepthRenderingRequired(&firstOwner, true);
    camera->update();
    CHECK(listener->notifications == before + 3);
    CHECK(listener->horizontalFov == Catch::Approx(42.0));
}

TEST_CASE("Orbit clearance notifies listeners and reports the terrain under the eye", "[camera][orbit]") {
    constexpr double earthRadiusMeters = 6378137.0;
    constexpr double terrainMeters = 1116.0;
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto concrete = std::dynamic_pointer_cast<MapCamera3d>(camera);
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    concrete->setDepthRenderingRequired(listener.get(), true);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    const Coord focus(4326, 8.036, 46.624, 0);
    camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 1500, focus);
    camera->update();
    camera->notifyListenerBoundsChange();
    // Without terrain the listeners see the sea-level focus.
    CHECK(listener->focusPointAltitude == Catch::Approx(0.0));
    const auto eyeBefore = camera->getLastCameraPosition();
    REQUIRE(eyeBefore.has_value());
    const auto notificationsBefore = listener->notifications;

    // Terrain arrives later, as DEM tiles do: the clearance moves the eye and the listeners
    // (tile selection) must learn about the new eye and the terrain under it on the next update.
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::TERRARIUM);
    auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{static_cast<float>(terrainMeters / earthRadiusMeters)}, 1, 1});
    const RectCoord world(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0.0),
                          Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, -90.0, 0.0));
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(world, 0, 0, 0, 0, 0), 1),
                                          std::make_shared<ClearanceTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    concrete->setTerrainElevationProvider(provider);
    camera->update(); // recomputes the matrices with the clearance and flags the notification
    camera->update(); // delivers it
    CHECK(listener->notifications > notificationsBefore);
    CHECK(listener->focusPointAltitude == Catch::Approx(terrainMeters).margin(1.0));
    const auto eyeAfter = camera->getLastCameraPosition();
    REQUIRE(eyeAfter.has_value());
    CHECK(Vec3DHelper::distance(*eyeBefore, *eyeAfter) * earthRadiusMeters > 100.0);
    // A steady camera does not keep notifying.
    const auto notificationsAfter = listener->notifications;
    camera->update();
    camera->update();
    CHECK(listener->notifications == notificationsAfter);
}

TEST_CASE("Atmosphere rays stay accurate at close orbit distances and globe scale", "[camera][orbit][atmosphere]") {
    const bool depthRequired = GENERATE(false, true);
    const double zoom = GENERATE(200.0, 2500.0, 86316.74575031098, 200000000.0);
    const float pitch = GENERATE(0.0f, 60.0f, 85.0f);
    const double latitude = GENERATE(0.0, 47.318, 89.0);
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({3024, 1898});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 326, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    camera->setDepthRenderingRequired(listener.get(), depthRequired);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, pitch}, {1, pitch}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    camera->setCameraConfig(config, std::nullopt, zoom, Coord(4326, 8.568, latitude, 0));
    camera->setRotation(-20, false);
    camera->setPaddingLeft(100);
    camera->update();
    camera->notifyListenerBoundsChange();

    std::vector<float> coefficients;
    REQUIRE(camera->computeSphereEffectCoefficients(coefficients));
    REQUIRE(coefficients.size() == 16);
    for (float value : coefficients) {
        REQUIRE(std::isfinite(value));
    }
    const auto eyeLocal = camera->getLastCameraPosition().value();
    const auto origin = camera->getOrigin();
    const Vec3D eye(eyeLocal.x + origin.x, eyeLocal.y + origin.y, eyeLocal.z + origin.z);
    const auto &view = listener->view;
    const auto &projection = listener->projection;
    for (float y : {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f}) {
        for (float x : {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f}) {
            CAPTURE(depthRequired, zoom, pitch, latitude, x, y);
            // Independent reference: pinhole ray from FOV/offset, rotated from
            // view space to world space, then its distance from the globe center.
            const double vx = (x + projection[8]) / projection[0];
            const double vy = (y + projection[9]) / projection[5];
            const Vec3D ray(view[0] * vx + view[1] * vy - view[2],
                           view[4] * vx + view[5] * vy - view[6],
                           view[8] * vx + view[9] * vy - view[10]);
            const double expected = std::hypot(eye.y * ray.z - eye.z * ray.y,
                                               eye.z * ray.x - eye.x * ray.z,
                                               eye.x * ray.y - eye.y * ray.x) / std::hypot(ray.x, ray.y, ray.z);
            // Evaluate the Metal/GLSL expression in float precision.
            float dx = x * coefficients[0] + y * coefficients[4] + coefficients[8];
            float dy = x * coefficients[1] + y * coefficients[5] + coefficients[9];
            float dz = x * coefficients[2] + y * coefficients[6] + coefficients[10];
            const float length = std::sqrt(dx * dx + dy * dy + dz * dz);
            dx /= length;
            dy /= length;
            dz /= length;
            const float cx = coefficients[13] * dz - coefficients[14] * dy;
            const float cy = coefficients[14] * dx - coefficients[12] * dz;
            const float cz = coefficients[12] * dy - coefficients[13] * dx;
            const float radius = std::sqrt(cx * cx + cy * cy + cz * cz);
            CHECK(std::isfinite(radius));
            CHECK(radius == Catch::Approx(expected).margin(2e-6).epsilon(2e-6));
        }
    }
}

namespace {
std::shared_ptr<Tiled2dMapElevationProvider> worldTerrainProvider(const std::shared_ptr<MapInterface> &map, double terrainMeters) {
    constexpr double earthRadiusMeters = 6378137.0;
    auto provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::TERRARIUM);
    auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{static_cast<float>(terrainMeters / earthRadiusMeters)}, 1, 1});
    const RectCoord world(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0.0),
                          Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, -90.0, 0.0));
    VectorSet<Tiled2dMapRasterTileInfo> tiles;
    tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(world, 0, 0, 0, 0, 0), 1),
                                          std::make_shared<ClearanceTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid));
    provider->onTilesUpdated(tiles);
    return provider;
}
} // namespace

TEST_CASE("Orbit focus lift resamples the terrain when the focus or the DEM changes", "[camera][orbit]") {
    // The DEM sample under the focus is cached by focus longitude/latitude and terrain revision;
    // each of these must still reach the smoothed focus lift.
    constexpr double earthRadiusMeters = 6378137.0;
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    camera->setDepthRenderingRequired(listener.get(), true);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});

    auto provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::TERRARIUM);
    const RectCoord bounds(Coord(CoordinateSystemIdentifiers::EPSG4326(), 7.9, 46.66, 0.0),
                           Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.2, 46.60, 0.0));
    const auto setTerrain = [&](std::vector<double> rowsMeters, int version) {
        std::vector<float> rows;
        for (const double meters : rowsMeters) {
            rows.push_back(static_cast<float>(meters / earthRadiusMeters));
        }
        auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{rows, 1, static_cast<int>(rows.size())});
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        tiles.insert(Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, 0, 0), version),
                                              std::make_shared<ClearanceTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr,
                                              grid));
        provider->onTilesUpdated(tiles);
    };
    const auto sample = [&](const Coord &coord) {
        const auto elevations = provider->sampleElevations({Coord(4326, coord.x, coord.y, 0)});
        REQUIRE(std::isfinite(elevations.front()));
        return elevations.front();
    };
    // Smoothing runs on wall-clock time: after a short pause the lift has moved a clear share
    // (1 - exp(-0.05 / 0.2) ~ 22 %) towards a resampled target, but a stale sample keeps it put.
    const auto expectMovedTowards = [&](double before, double target) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        camera->update();
        const auto lift = camera->orbitFocusLiftMeters();
        REQUIRE(lift.has_value());
        CAPTURE(before, target, *lift);
        CHECK(std::abs(*lift - before) > 0.1 * std::abs(target - before));
        CHECK(std::abs(target - *lift) < std::abs(target - before));
        return *lift;
    };

    setTerrain({500.0, 800.0, 1100.0, 1400.0}, 1);
    camera->setTerrainElevationProvider(provider);
    const Coord focus(4326, 8.036, 46.645, 0);
    camera->setCameraConfig(config, std::nullopt, 5000, focus);
    camera->update();
    const auto initialTarget = sample(focus);
    REQUIRE(camera->orbitFocusLiftMeters().has_value());
    CHECK(*camera->orbitFocusLiftMeters() == Catch::Approx(initialTarget).margin(0.01));
    // Unchanged focus and DEM keep the cached sample, so the lift stays settled.
    camera->update();
    CHECK(*camera->orbitFocusLiftMeters() == Catch::Approx(initialTarget).margin(0.01));

    SECTION("new DEM data under a stationary focus") {
        setTerrain({1500.0, 1800.0, 2100.0, 2400.0}, 2);
        const auto newTarget = sample(focus);
        REQUIRE(std::abs(newTarget - initialTarget) > 500.0);
        expectMovedTowards(initialTarget, newTarget);
    }

    SECTION("a focus moving over the same DEM") {
        const Coord moved(4326, focus.x, 46.612, 0);
        const auto newTarget = sample(moved);
        REQUIRE(std::abs(newTarget - initialTarget) > 300.0);
        camera->moveToCenterPosition(moved, false);
        expectMovedTowards(initialTarget, newTarget);
    }

    SECTION("a provider replaced between two updates") {
        // The new provider reports the same tile revision as the old one.
        camera->clearTerrainElevationProvider(provider);
        provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                 RasterDemEncoding::TERRARIUM);
        setTerrain({3000.0, 3000.0, 3000.0, 3000.0}, 1);
        camera->setTerrainElevationProvider(provider);
        expectMovedTowards(initialTarget, sample(focus));
    }

    SECTION("a provider removed and added again") {
        camera->clearTerrainElevationProvider(provider);
        camera->update();
        CHECK_FALSE(camera->orbitFocusLiftMeters().has_value());
        setTerrain({3000.0, 3000.0, 3000.0, 3000.0}, 2);
        camera->setTerrainElevationProvider(provider);
        camera->update();
        REQUIRE(camera->orbitFocusLiftMeters().has_value());
        CHECK(*camera->orbitFocusLiftMeters() == Catch::Approx(sample(focus)).margin(0.01));
    }
}

TEST_CASE("Orbit focus lift ignores a fallback to coarser DEM tiles under a stationary focus", "[camera][orbit]") {
    // The lift moves the eye, and the eye selects the DEM tiles. If dropping the finer tile let the
    // coarser fallback move the lift, the finer tile would load again and the focus altitude would
    // alternate between both levels.
    constexpr double earthRadiusMeters = 6378137.0;
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = std::dynamic_pointer_cast<MapCamera3d>(map->getCamera());
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    camera->setDepthRenderingRequired(listener.get(), true);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});

    auto provider = std::make_shared<Tiled2dMapElevationProvider>(map->getCoordinateConverterHelper(), 1.0,
                                                                  RasterDemEncoding::TERRARIUM);
    const RectCoord world(Coord(CoordinateSystemIdentifiers::EPSG4326(), -180.0, 90.0, 0.0),
                          Coord(CoordinateSystemIdentifiers::EPSG4326(), 180.0, -90.0, 0.0));
    const RectCoord local(Coord(CoordinateSystemIdentifiers::EPSG4326(), 7.9, 46.66, 0.0),
                          Coord(CoordinateSystemIdentifiers::EPSG4326(), 8.2, 46.60, 0.0));
    const auto tile = [&](const RectCoord &bounds, int zoom, double meters, int version) {
        auto grid = std::make_shared<CpuElevationGrid>(CpuElevationGrid{{static_cast<float>(meters / earthRadiusMeters)}, 1, 1});
        return Tiled2dMapRasterTileInfo(Tiled2dMapVersionedTileInfo(Tiled2dMapTileInfo(bounds, 0, 0, 0, zoom, zoom), version),
                                        std::make_shared<ClearanceTestTextureHolder>(), {}, TileState::VISIBLE, 1, nullptr, grid);
    };
    const auto setTiles = [&](std::vector<Tiled2dMapRasterTileInfo> infos) {
        VectorSet<Tiled2dMapRasterTileInfo> tiles;
        for (auto &info : infos) {
            tiles.insert(info);
        }
        provider->onTilesUpdated(tiles);
    };
    const auto settledLift = [&] {
        // Long enough for the smoothing to settle on an accepted target.
        for (int i = 0; i < 40; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            camera->update();
        }
        const auto lift = camera->orbitFocusLiftMeters();
        REQUIRE(lift.has_value());
        return *lift;
    };

    setTiles({tile(world, 0, 500.0, 1), tile(local, 10, 2000.0, 1)});
    camera->setTerrainElevationProvider(provider);
    const Coord focus(4326, 8.036, 46.645, 0);
    camera->setCameraConfig(config, std::nullopt, 5000, focus);
    camera->update();
    CHECK(settledLift() == Catch::Approx(2000.0).margin(0.1));

    // The finer tile is dropped; the coarse world tile still covers the focus.
    setTiles({tile(world, 0, 500.0, 1)});
    CHECK(settledLift() == Catch::Approx(2000.0).margin(0.1));

    // Refreshed data at the finer level is still accepted.
    setTiles({tile(world, 0, 500.0, 1), tile(local, 10, 2200.0, 2)});
    CHECK(settledLift() == Catch::Approx(2200.0).margin(0.1));

    // A moved focus starts over with whatever data is available.
    setTiles({tile(world, 0, 500.0, 1)});
    camera->moveToCenterPosition(Coord(4326, focus.x, 46.612, 0), false);
    CHECK(settledLift() == Catch::Approx(500.0).margin(0.1));
}

TEST_CASE("Orbit listeners follow terrain and provider changes that do not push the eye", "[camera][orbit]") {
    constexpr double earthRadiusMeters = 6378137.0;
    auto context = std::make_shared<CameraTestRenderingContext>();
    context->setViewportSize({1179, 2556});
    auto map = MapInterface::create(nullptr, nullptr, context, MapConfig(CoordinateSystemFactory::getUnitSphereSystem()),
                                    std::make_shared<OrbitTestScheduler>(), 160, true);
    auto camera = map->getCamera();
    auto concrete = std::dynamic_pointer_cast<MapCamera3d>(camera);
    auto listener = std::make_shared<OrbitTileListener>();
    camera->addListener(listener);
    concrete->setDepthRenderingRequired(listener.get(), true);
    auto config = Camera3dConfigFactory::getGlobeConfig(200);
    config.pitchInterpolationValues = CameraInterpolation({{0, 60}, {1, 60}});
    config.verticalDisplacementInterpolationValues = CameraInterpolation({{0, 0}, {1, 0}});
    const Coord focus(4326, 8.036, 46.624, 0);
    const auto settle = [&] {
        camera->update(); // recomputes the matrices and flags a notification when the published state drifted
        camera->update(); // delivers it
    };
    const auto steady = [&] {
        const auto notifications = listener->notifications;
        settle();
        CHECK(listener->notifications == notifications);
    };

    SECTION("DEM data arriving below a stationary safe eye lifts the focus onto it and publishes the terrain") {
        constexpr double terrainMeters = 300.0;
        camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 20000, focus);
        camera->update();
        camera->notifyListenerBoundsChange();
        const auto eyeBefore = camera->getLastCameraPosition();
        REQUIRE(eyeBefore.has_value());
        // Precondition: the eye already sits well above the terrain, so no clearance push happens.
        const double lo = (focus.x - 180.0) * M_PI / 180.0;
        const double la = (focus.y - 90.0) * M_PI / 180.0;
        const Vec3D focusUnit(std::sin(la) * std::cos(lo), std::cos(la), -std::sin(la) * std::sin(lo));
        const double radius = std::hypot(focusUnit.x + eyeBefore->x, focusUnit.y + eyeBefore->y, focusUnit.z + eyeBefore->z);
        REQUIRE((radius - 1.0) * earthRadiusMeters > terrainMeters + 100.0);
        const auto notificationsBefore = listener->notifications;

        auto provider = worldTerrainProvider(map, terrainMeters);
        concrete->setTerrainElevationProvider(provider);
        settle();
        CHECK(listener->notifications > notificationsBefore);
        CHECK(listener->focusPointAltitude == Catch::Approx(terrainMeters).margin(1.0));
        const auto eyeAfter = camera->getLastCameraPosition();
        REQUIRE(eyeAfter.has_value());
        // The focus rests on the terrain now, so the whole view moves up by the terrain height.
        CHECK(Vec3DHelper::distance(*eyeBefore, *eyeAfter) * earthRadiusMeters == Catch::Approx(terrainMeters).margin(0.5));
        steady();
    }

    SECTION("removing the clamping provider while a depth owner remains moves the eye back and notifies") {
        constexpr double terrainMeters = 1116.0;
        auto provider = worldTerrainProvider(map, terrainMeters);
        concrete->setTerrainElevationProvider(provider);
        camera->asMapCamera3d()->setCameraConfig(config, std::nullopt, 1500, focus);
        camera->update();
        camera->notifyListenerBoundsChange();
        CHECK(listener->focusPointAltitude == Catch::Approx(terrainMeters).margin(1.0));
        const auto clampedEye = camera->getLastCameraPosition();
        REQUIRE(clampedEye.has_value());
        steady();
        const auto notificationsBefore = listener->notifications;

        concrete->clearTerrainElevationProvider(provider);
        settle();
        CHECK(listener->notifications > notificationsBefore);
        CHECK(listener->focusPointAltitude == Catch::Approx(0.0));
        const auto releasedEye = camera->getLastCameraPosition();
        REQUIRE(releasedEye.has_value());
        CHECK(Vec3DHelper::distance(*clampedEye, *releasedEye) * earthRadiusMeters > 100.0);
        steady();
    }
}
