#include "DoubleAnimation.h"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Zero-duration animation completes at its final value") {
    double value = 10.0;
    bool didFinish = false;

    DoubleAnimation concreteAnimation(
        0,
        10.0,
        20.0,
        InterpolatorFunction::EaseIn,
        [&value](double updatedValue) {
            value = updatedValue;
        },
        [&didFinish] {
            didFinish = true;
        });
    AnimationInterface *animation = &concreteAnimation;

    animation->start();
    animation->update();

    REQUIRE(value == 20.0);
    REQUIRE(didFinish);
    REQUIRE(animation->isFinished());
}
