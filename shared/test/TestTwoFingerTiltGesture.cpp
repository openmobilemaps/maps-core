#include "DefaultTouchHandler.h"
#include "SimpleTouchInterface.h"
#include "TouchEvent.h"
#include "TwoFingerTiltGesture.h"
#include "Vec2FHelper.h"
#include "catch2/catch_approx.hpp"
#include "catch2/catch_test_macros.hpp"

namespace {
using Points = TwoFingerTiltGesture::Points;
using Mode = TwoFingerTiltGesture::Mode;
const Points start = {Vec2F(100, 100), Vec2F(200, 100)};
Points shifted(Points points, float y) {
    for (auto &p : points)
        p.y += y;
    return points;
}
class Target : public SimpleTouchInterface, public TiltGestureTarget {
  public:
    bool enabled = true;
    std::vector<float> deltas;
    int transforms = 0, clears = 0, taps = 0;
    bool isTiltGestureEnabled() override { return enabled; }
    void applyTiltGesture(float delta) override { deltas.push_back(delta); }
    bool onTwoFingerMove(const std::vector<Vec2F> &, const std::vector<Vec2F> &) override {
        ++transforms;
        return true;
    }
    bool onTwoFingerClick(const Vec2F &, const Vec2F &) override { ++taps; return true; }
    void clearTouch() override { ++clears; }
};
} // namespace

TEST_CASE("Direct tilt keeps small input combinable and locks dominant intent", "[gestures][tilt]") {
    for (float direction : {-1.f, 1.f}) {
        TwoFingerTiltGesture gesture(start);
        CHECK(gesture.update(shifted(start, direction * 3)) == Mode::Pending);
        CHECK(gesture.update(shifted(start, direction * 10)) == Mode::Combined);
        CHECK(*gesture.tiltDelta == 0);
        CHECK(gesture.transformPoints[0].y == 100);
        CHECK(gesture.update(shifted(start, direction * 30)) == Mode::Tilt);
        CHECK(*gesture.tiltDelta == direction * 20);
        CHECK(gesture.update({Vec2F(50, 100), Vec2F(250, 140)}) == Mode::Tilt);
    }
    for (float spacing : {30.f, 60.f, 100.f, 300.f}) {
        Points initial = {Vec2F(100, 100), Vec2F(100 + spacing, 100)};
        TwoFingerTiltGesture gesture(initial);
        Points drift = {Vec2F(97, 101), Vec2F(103 + spacing, 101)};
        CHECK(gesture.update(drift) == Mode::Pending);
        CHECK(gesture.update(shifted(drift, 9)) == Mode::Combined);
    }
    for (Points transform : {Points{Vec2F(92, 100), Vec2F(208, 100)}, Points{Vec2F(100, 90), Vec2F(200, 110)}}) {
        TwoFingerTiltGesture gesture(start);
        CHECK(gesture.update(transform) == Mode::Combined);
        CHECK_FALSE(gesture.tiltDelta);
        CHECK(gesture.update(shifted(transform, 15)) == Mode::Combined);
        CHECK(gesture.update(shifted(transform, 35)) == Mode::Tilt);
        CHECK(*gesture.tiltDelta == 20);
    }
    SECTION("large mixed motion stays combined") {
        TwoFingerTiltGesture gesture(start);
        CHECK(gesture.update({Vec2F(80, 130), Vec2F(220, 130)}) == Mode::Combined);
        CHECK(gesture.update({Vec2F(70, 140), Vec2F(230, 140)}) == Mode::Combined);
        CHECK(*gesture.tiltDelta == 10);
        CHECK(gesture.transformPoints[0].y == 100);
    }
    SECTION("transform lock preserves prior tilt offset") {
        TwoFingerTiltGesture gesture(start);
        CHECK(gesture.update(shifted(start, 10)) == Mode::Combined);
        CHECK(gesture.update({Vec2F(60, 115), Vec2F(240, 115)}) == Mode::Transform);
        CHECK(gesture.transformPoints[0].y == 105);
        CHECK(gesture.update(shifted(start, 60)) == Mode::Transform);
    }
    SECTION("one moving finger and dominant rotation do not tilt") {
        TwoFingerTiltGesture gesture(start);
        CHECK(gesture.update({Vec2F(100, 100), Vec2F(200, 160)}) != Mode::Tilt);
        CHECK_FALSE(gesture.hasTilt);
        TwoFingerTiltGesture rotation(start);
        CHECK(rotation.update({Vec2F(100, 80), Vec2F(200, 120)}) == Mode::Transform);
    }
}

TEST_CASE("Shared direct touch routing normalizes scales and ends gestures without leftover pan", "[gestures][tilt]") {
    for (float scale : {1.f, 2.f, 3.f}) {
        auto target = std::make_shared<Target>();
        DefaultTouchHandler handler(nullptr, 160 * scale);
        handler.addListener(target);
        const auto send = [&](TouchAction action, std::vector<Vec2F> points) {
            for (auto &p : points)
                p = p * scale;
            handler.onTouchEvent(TouchEvent(points, 0, action, scale));
        };
        send(TouchAction::DOWN, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(100, 110), Vec2F(200, 110)});
        send(TouchAction::MOVE, {Vec2F(100, 130), Vec2F(200, 130)});
        REQUIRE(target->deltas == std::vector<float>{0, 20});
        CHECK(target->transforms == 0);
        send(TouchAction::UP, {Vec2F(100, 130)});
        send(TouchAction::MOVE, {Vec2F(100, 230)});
        send(TouchAction::DOWN, {Vec2F(100, 230), Vec2F(200, 230)});
        send(TouchAction::MOVE, {Vec2F(100, 260), Vec2F(200, 260)});
        CHECK(target->deltas.size() == 2);
        send(TouchAction::UP, {});
        send(TouchAction::DOWN, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(80, 130), Vec2F(220, 130)});
        CHECK(target->transforms == 1);
        send(TouchAction::MOVE, {Vec2F(70, 140), Vec2F(230, 140)});
        CHECK(target->transforms == 2);
        CHECK(target->deltas.back() == 10);
        send(TouchAction::CANCEL, {});
        target->enabled = false;
        send(TouchAction::DOWN, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(100, 130), Vec2F(200, 130)});
        CHECK(target->transforms == 3);
        CHECK(target->deltas.size() == 4);
    }
}

TEST_CASE("Synthetic trackpad input never enters direct tilt", "[gestures][tilt]") {
    auto target = std::make_shared<Target>();
    DefaultTouchHandler handler(nullptr, 160);
    handler.addListener(target);
    handler.onTouchEvent(TouchEvent({start[0], start[1]}, 0, TouchAction::DOWN, std::nullopt));
    handler.onTouchEvent(TouchEvent({start[0], start[1]}, 0, TouchAction::MOVE, std::nullopt));
    handler.onTouchEvent(TouchEvent({Vec2F(100, 140), Vec2F(200, 140)}, 0, TouchAction::MOVE, std::nullopt));
    CHECK(target->transforms == 1);
    CHECK(target->deltas.empty());
}

TEST_CASE("Direct tilt resets on extra fingers and camera capability changes", "[gestures][tilt]") {
    auto target = std::make_shared<Target>();
    DefaultTouchHandler handler(nullptr, 160);
    handler.addListener(target);
    const auto send = [&](TouchAction action, std::vector<Vec2F> points) {
        handler.onTouchEvent(TouchEvent(points, 0, action, 1));
    };
    send(TouchAction::DOWN, {start[0], start[1]});
    send(TouchAction::MOVE, {Vec2F(100, 110), Vec2F(200, 110)});
    REQUIRE(target->deltas.size() == 1);
    SECTION("third finger cancels until all fingers lift") {
        send(TouchAction::DOWN, {start[0], start[1], Vec2F(300, 100)});
        send(TouchAction::UP, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(100, 150), Vec2F(200, 150)});
        CHECK(target->deltas.size() == 1);
    }
    SECTION("fixing pitch mid-gesture suppresses further movement") {
        target->enabled = false;
        send(TouchAction::MOVE, {Vec2F(100, 150), Vec2F(200, 150)});
        target->enabled = true;
        send(TouchAction::MOVE, {Vec2F(100, 180), Vec2F(200, 180)});
        CHECK(target->deltas.size() == 1);
    }
    send(TouchAction::UP, {});
    send(TouchAction::DOWN, {start[0], start[1]});
    send(TouchAction::MOVE, {Vec2F(100, 110), Vec2F(200, 110)});
    CHECK(target->deltas.size() == 2);
}

TEST_CASE("Recognized small pinch does not become a two-finger tap on release", "[gestures][tilt]") {
    auto target = std::make_shared<Target>();
    DefaultTouchHandler handler(nullptr, 160);
    handler.addListener(target);
    handler.onTouchEvent(TouchEvent({start[0], start[1]}, 0, TouchAction::DOWN, 1));
    handler.onTouchEvent(TouchEvent({Vec2F(96, 100), Vec2F(204, 100)}, 0, TouchAction::MOVE, 1));
    REQUIRE(target->transforms == 1);
    handler.onTouchEvent(TouchEvent({}, 0, TouchAction::UP, 1));
    CHECK(target->taps == 0);
    handler.onTouchEvent(TouchEvent({start[0], start[1]}, 0, TouchAction::DOWN, 1));
    handler.onTouchEvent(TouchEvent({}, 0, TouchAction::UP, 1));
    CHECK(target->taps == 1);
}

namespace {
class Observer : public SimpleTouchInterface {
  public:
    bool consume = false;
    int transforms = 0, completes = 0;
    bool onTwoFingerMove(const std::vector<Vec2F> &, const std::vector<Vec2F> &) override {
        ++transforms;
        return consume;
    }
    bool onTwoFingerMoveComplete() override {
        ++completes;
        return consume;
    }
};
} // namespace

TEST_CASE("Listeners ahead of the camera keep their two-finger consumption semantics", "[gestures][tilt]") {
    auto target = std::make_shared<Target>();
    auto observer = std::make_shared<Observer>();
    DefaultTouchHandler handler(nullptr, 160);
    handler.addListener(target);
    handler.addListener(observer); // higher priority than the tilt-capable camera
    const auto send = [&](TouchAction action, std::vector<Vec2F> points) {
        handler.onTouchEvent(TouchEvent(points, 0, action, 1));
    };
    SECTION("a consuming listener receives vertical movement instead of the camera tilting") {
        observer->consume = true;
        send(TouchAction::DOWN, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(100, 110), Vec2F(200, 110)});
        send(TouchAction::MOVE, {Vec2F(100, 140), Vec2F(200, 140)});
        CHECK(observer->transforms == 2);
        CHECK(target->deltas.empty());
        CHECK(target->transforms == 0);
        send(TouchAction::UP, {});
        CHECK(observer->completes == 1);
        // The next gesture is arbitrated again from scratch.
        observer->consume = false;
        send(TouchAction::DOWN, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(100, 130), Vec2F(200, 130)});
        CHECK(target->deltas.size() == 1);
    }
    SECTION("a declining listener observes each movement once and the camera tilts") {
        send(TouchAction::DOWN, {start[0], start[1]});
        send(TouchAction::MOVE, {Vec2F(100, 110), Vec2F(200, 110)});
        send(TouchAction::MOVE, {Vec2F(100, 130), Vec2F(200, 130)});
        CHECK(observer->transforms == 2);
        CHECK(target->deltas == std::vector<float>{0, 20});
        CHECK(target->transforms == 0);
        send(TouchAction::MOVE, {Vec2F(80, 130), Vec2F(220, 130)});
        CHECK(observer->transforms == 3);
        CHECK(target->deltas.size() == 3);
    }
}
