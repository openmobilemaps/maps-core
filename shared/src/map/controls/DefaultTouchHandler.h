/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "SchedulerInterface.h"
#include "TouchHandlerInterface.h"
#include "TouchHandlerInternalAccess.h"
#include "Vec2F.h"
#include "TwoFingerTiltGesture.h"
#include "TiltGestureTarget.h"
#include <list>
#include <map>
#include <mutex>

class DefaultTouchHandler : public TouchHandlerInterface, public TouchHandlerInternalAccess {

public:
    DefaultTouchHandler(const std::shared_ptr<SchedulerInterface> SchedulerInterface, float density);

    virtual void onTouchEvent(const TouchEvent &touchEvent) override;

    virtual void addListener(const std::shared_ptr<TouchInterface> &listener) override;

    virtual void removeListener(const std::shared_ptr<TouchInterface> &listener) override;

    virtual void insertListener(const std::shared_ptr<TouchInterface> &listener, int32_t index) override;

    void insertInternalListener(const std::shared_ptr<TouchInterface> &listener, Priority priority) override;

private:
    void insertListenerAtPriority(const std::shared_ptr<TouchInterface> &listener, int64_t index);
    struct ListenerEntry {
        int64_t index;
        std::shared_ptr<TouchInterface> listener;
    };

    enum TouchHandlingState {
        IDLE,
        ONE_FINGER_DOWN,
        ONE_FINGER_MOVING,
        ONE_FINGER_UP_AFTER_CLICK,
        ONE_FINGER_DOUBLE_CLICK_DOWN,
        ONE_FINGER_DOUBLE_CLICK_MOVE,
        TWO_FINGER_DOWN,
        TWO_FINGER_MOVING,
        ONE_FINGER_AFTER_TWO
    };

    void handleTouchDown(Vec2F position);

    void handleMove(Vec2F delta);

    void handleTouchUp();

    void handleScroll(Vec2F position, float delta);

    void handleTouchCancel();

    void handleHover(Vec2F position);

    void handleHoverComplete();

    void handleTwoFingerDown();

    void handleTwoFingerMove(std::tuple<Vec2F, Vec2F> oldpointer, std::tuple<Vec2F, Vec2F> pointer,
                             const std::shared_ptr<TouchInterface> &firstListener = nullptr);

    void handleTwoFingerUp(std::tuple<Vec2F, Vec2F> doubleTouchPointer);

    void handleMoreThanTwoFingers();

    std::recursive_mutex stateMutex;

    void checkState();
    bool handleDirectTouch(const TouchEvent &event);
    bool offerTwoFingerMoveAheadOfTiltTarget(const std::tuple<Vec2F, Vec2F> &oldPointer, const std::tuple<Vec2F, Vec2F> &newPointer);
    std::optional<TwoFingerTiltGesture> directTilt;
    std::shared_ptr<TiltGestureTarget> tiltTarget;
    std::shared_ptr<TouchInterface> tiltListener;
    std::optional<TwoFingerTiltGesture::Points> forwardedDirectPoints;
    std::tuple<Vec2F, Vec2F> directRawPointer{Vec2F(0, 0), Vec2F(0, 0)};
    float directScale = 1;
    bool directPair = false;
    bool directDelegated = false;
    bool suppressDirectTouches = false;


    int32_t TWO_FINGER_TOUCH_TIMEOUT = 100;
    int32_t DOUBLE_TAP_TIMEOUT = 300;
    int32_t LONG_PRESS_TIMEOUT = 500;
    int32_t CLICK_DISTANCE_MM = 3;

    float clickDistancePx;

    std::recursive_mutex listenerMutex;
    std::list<ListenerEntry> listeners; // ordered by the decreasing index

    const std::weak_ptr<SchedulerInterface> scheduler;

    TouchHandlingState state;
    int64_t stateTime;

    Vec2F touchPosition;
    Vec2F touchStartPosition;

    std::tuple<Vec2F, Vec2F> pointer;
    std::tuple<Vec2F, Vec2F> oldPointer;
};
