/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "DefaultTouchHandler.h"
#include <algorithm>
#include "DateHelper.h"
#include "LambdaTask.h"
#include "Logger.h"
#include "TouchEvent.h"
#include "TouchInterface.h"
#include "Vec2FHelper.h"
#include <cmath>

void TouchHandlerInternalAccess::insert(const std::shared_ptr<TouchHandlerInterface> &handler,
                                       const std::shared_ptr<TouchInterface> &listener, Priority priority) {
    if (auto access = std::dynamic_pointer_cast<TouchHandlerInternalAccess>(handler)) {
        access->insertInternalListener(listener, priority);
    } else {
        // The public API cannot reserve priorities below INT32_MIN. For
        // custom handlers without this capability, retain camera ordering
        // at the lowest representable indices as a best-effort fallback.
        handler->insertListener(listener, std::numeric_limits<int32_t>::min() +
                                            (priority == Priority::xrCamera ? 1 : 0));
    }
}

DefaultTouchHandler::DefaultTouchHandler(std::shared_ptr<SchedulerInterface> scheduler, float density)
    : scheduler(scheduler)
    , clickDistancePx(CLICK_DISTANCE_MM * density / 25.4)
    , state(IDLE)
    , stateTime(0)
    , touchPosition(0, 0)
    , touchStartPosition(0, 0)
    , pointer(Vec2F(0, 0), Vec2F(0, 0))
    , oldPointer(Vec2F(0, 0), Vec2F(0, 0)) {}

void DefaultTouchHandler::addListener(const std::shared_ptr<TouchInterface> &listener) {
    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    if (listeners.empty()) {
        listeners.push_back({0, listener});
    } else {
        // An ordinary listener added to a camera-only handler starts at zero.
        // Otherwise preserve its position immediately above existing layers.
        const auto highest = listeners.begin()->index;
        auto newIndex = highest < std::numeric_limits<int32_t>::min() ? 0 : highest + 1;
        listeners.push_front({newIndex, listener});
    }
}

void DefaultTouchHandler::insertListener(const std::shared_ptr<TouchInterface> &listener, int32_t index) {
    insertListenerAtPriority(listener, index);
}

void DefaultTouchHandler::insertInternalListener(const std::shared_ptr<TouchInterface> &listener, Priority priority) {
    insertListenerAtPriority(listener, TouchHandlerInternalAccess::index(priority));
}

void DefaultTouchHandler::insertListenerAtPriority(const std::shared_ptr<TouchInterface> &listener, int64_t index) {
    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    const auto position = std::find_if(listeners.begin(), listeners.end(),
        [index](const auto &entry) { return entry.index <= index; });
    listeners.insert(position, {index, listener});
}

void DefaultTouchHandler::removeListener(const std::shared_ptr<TouchInterface> &listener) {
    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    for (auto it = listeners.begin(); it != listeners.end();) {
        if (it->listener == listener) {
            listeners.erase(it++);
        } else {
            ++it;
        }
    }
}

void DefaultTouchHandler::onTouchEvent(const TouchEvent &touchEvent) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (handleDirectTouch(touchEvent)) return;

    switch (touchEvent.touchAction) {
    case TouchAction::HOVER: {
        if (!touchEvent.pointers.empty()) {
            touchPosition = touchEvent.pointers[0];
            handleHover(touchPosition);
        }
        return;
    }
    case TouchAction::HOVER_EXIT: {
        handleHoverComplete();
        return;
    }
    default:
        break;
    }

    if (touchEvent.pointers.size() == 1) {

        switch (touchEvent.touchAction) {
        case TouchAction::DOWN: {
            touchPosition = touchEvent.pointers[0];
            touchStartPosition = touchPosition;
            handleTouchDown(touchPosition);
            break;
        }

        case TouchAction::MOVE: {
            if (state != ONE_FINGER_DOWN && state != ONE_FINGER_DOUBLE_CLICK_DOWN && state != ONE_FINGER_MOVING &&
                state != ONE_FINGER_DOUBLE_CLICK_MOVE) {
                touchPosition = touchEvent.pointers[0];
            }

            Vec2F delta = Vec2F(touchEvent.pointers[0].x - touchPosition.x, touchEvent.pointers[0].y - touchPosition.y);

            touchPosition = touchEvent.pointers[0];

            handleMove(delta);
            break;
        }

        case TouchAction::UP: {
            handleTouchUp();
            break;
        }

        case TouchAction::SCROLL: {
            touchPosition = touchEvent.pointers[0];
            handleScroll(touchPosition, touchEvent.scrollDelta);
            break;
        }

        case TouchAction::CANCEL: {
            handleTouchCancel();
            break;
        }
        case TouchAction::HOVER:
        case TouchAction::HOVER_EXIT:
            break;
        }

    } else if (touchEvent.pointers.size() == 2) {

        switch (touchEvent.touchAction) {
        case TouchAction::DOWN: {
            pointer = {Vec2F(0, 0), Vec2F(0, 0)};
            oldPointer = {touchEvent.pointers[0], touchEvent.pointers[1]};
            handleTwoFingerDown();
            break;
        }

        case TouchAction::MOVE: {
            oldPointer = pointer;
            pointer = {touchEvent.pointers[0], touchEvent.pointers[1]};

            if (std::get<0>(oldPointer).x != 0 || std::get<0>(oldPointer).y != 0 || std::get<1>(oldPointer).x != 0 ||
                std::get<1>(oldPointer).y != 0) {
                handleTwoFingerMove(oldPointer, pointer);
            }

            oldPointer = pointer;
            break;
        }

        case TouchAction::UP: {
            handleTwoFingerUp(oldPointer);
            break;
        }
        case TouchAction::SCROLL: {
            // TO_CHECK
            // idk how to handle zoom/scroll with two fingers - does this even make sense?
            // doing nothing for now
            break;
        }

        case TouchAction::CANCEL: {
            handleTouchCancel();
            break;
        }
        case TouchAction::HOVER:
        case TouchAction::HOVER_EXIT:
            break;
        }

    } else {
        pointer = {Vec2F(0, 0), Vec2F(0, 0)};
        oldPointer = {Vec2F(0, 0), Vec2F(0, 0)};
        handleMoreThanTwoFingers();
    }
}

static bool multiTouchMoved(std::tuple<Vec2F, Vec2F> &pointer1, std::tuple<Vec2F, Vec2F> &pointer2, float value) {
    float diffA = Vec2FHelper::distance(std::get<0>(pointer1), std::get<0>(pointer2));
    float diffB = Vec2FHelper::distance(std::get<1>(pointer1), std::get<1>(pointer2));
    return (diffA > value || diffB > value);
}

void DefaultTouchHandler::handleTouchDown(Vec2F position) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onHoverComplete()) {
                break;
            }
        }
    }

    if (state == ONE_FINGER_UP_AFTER_CLICK && stateTime >= DateHelper::currentTimeMillis() - DOUBLE_TAP_TIMEOUT) {
        state = ONE_FINGER_DOUBLE_CLICK_DOWN;
    } else {
#ifdef ENABLE_TOUCH_LOGGING
        LogDebug <<= "TouchHandler: is touching down (one finger)";
#endif
        state = ONE_FINGER_DOWN;
    }
    stateTime = DateHelper::currentTimeMillis();
    auto strongScheduler = scheduler.lock();
    if (strongScheduler) {
        // WEB_EXTRAS: throughout this file, execute delayed tasks in main thread, aka GRAPHICS queue. With COMPUTATION, selection delegate (and potentially other click callbacks) would be invoked from background thread, accessing em::val from wrong thread.
        strongScheduler->addTask(std::make_shared<LambdaTask>(
                                                              TaskConfig("DefaultTouchHandler_longPress", LONG_PRESS_TIMEOUT, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                                                              [this] { checkState(); }));
    }
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onTouchDown(position)) {
                break;
            }
        }
    }
}

void DefaultTouchHandler::handleMove(Vec2F delta) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

#ifdef ENABLE_TOUCH_LOGGING
    LogDebug <<= "TouchHandler: handle move";
#endif
    if (Vec2FHelper::distance(touchStartPosition, touchPosition) > clickDistancePx) {
#ifdef ENABLE_TOUCH_LOGGING
        LogDebug <<= "TouchHandler: moved large distance";
#endif
        if (state == ONE_FINGER_DOUBLE_CLICK_DOWN || state == ONE_FINGER_DOUBLE_CLICK_MOVE) {
            state = ONE_FINGER_DOUBLE_CLICK_MOVE;
        }
        else if (state == TWO_FINGER_DOWN) {
            state = TWO_FINGER_MOVING;
        }
        else if (state == ONE_FINGER_AFTER_TWO) {
            // no action
        }
        else {
#ifdef ENABLE_TOUCH_LOGGING
            LogDebug <<= "TouchHandler: is moving now";
#endif
            state = ONE_FINGER_MOVING;
        }
        stateTime = DateHelper::currentTimeMillis();
    }
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onMove(delta,
                                 state == ONE_FINGER_MOVING,             // confirmed
                                 state == ONE_FINGER_DOUBLE_CLICK_MOVE)) // double click move
            {
                break;
            }
        }
    }
}

void DefaultTouchHandler::handleTouchUp() {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state == ONE_FINGER_DOUBLE_CLICK_MOVE) {
#ifdef ENABLE_TOUCH_LOGGING
        LogDebug <<= "TouchHandler: double click move ended";
#endif
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onOneFingerDoubleClickMoveComplete()) {
                    break;
                }
            }
        }
        state = IDLE;
    } else if (state == ONE_FINGER_DOUBLE_CLICK_DOWN) {
#ifdef ENABLE_TOUCH_LOGGING
        LogDebug <<= "TouchHandler: double click detected";
#endif
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onDoubleClick(touchPosition)) {
                    break;
                }
            }
        }
        state = IDLE;
    } else if (state == ONE_FINGER_DOWN) {
#ifdef ENABLE_TOUCH_LOGGING
        LogDebug <<= "TouchHandler: unconfirmed click detected";
#endif
        bool clickHandled = false;
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onClickUnconfirmed(touchPosition)) {
                    clickHandled = true;
                    break;
                }
            }
        }
        if (clickHandled) {
            state = IDLE;
        } else {
            state = ONE_FINGER_UP_AFTER_CLICK;
            auto strongScheduler = scheduler.lock();
            if (strongScheduler) {
                strongScheduler->addTask(std::make_shared<LambdaTask>(
                                                                      TaskConfig("DefaultTouchHandler_doubleTap", DOUBLE_TAP_TIMEOUT, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                                                                      [this] { checkState(); }));
            }
        }

    } else if (state == TWO_FINGER_DOWN && stateTime >= DateHelper::currentTimeMillis() - TWO_FINGER_TOUCH_TIMEOUT) {
#ifdef ENABLE_TOUCH_LOGGING
        LogDebug <<= "TouchHandler: Two finger click detected";
#endif
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onTwoFingerClick(std::get<0>(oldPointer), std::get<1>(oldPointer))) {
                    break;
                }
            }
        }

    } else {
        if (state == ONE_FINGER_MOVING) {
            {
                std::lock_guard<std::recursive_mutex> lock(listenerMutex);
                for (auto &[index, listener]: listeners) {
                    if (listener->onMoveComplete()) {
                        break;
                    }
                }
            }
        }

        if (state == TWO_FINGER_DOWN || state == TWO_FINGER_MOVING) {
            state = ONE_FINGER_AFTER_TWO;
            stateTime = DateHelper::currentTimeMillis();
            auto strongScheduler = scheduler.lock();
            if (strongScheduler) {
                strongScheduler->addTask(std::make_shared<LambdaTask>(
                                                                      TaskConfig("DefaultTouchHandler_oneFingerAfterTwo", TWO_FINGER_TOUCH_TIMEOUT, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                                                                      [this] { checkState(); }));
            }
        }
        else {
            state = IDLE;
        }
    }
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            listener->clearTouch();
        }
    }
    stateTime = DateHelper::currentTimeMillis();
}

void DefaultTouchHandler::handleScroll(Vec2F position, float delta) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

#ifdef ENABLE_TOUCH_LOGGING
    LogDebug <<= "TouchHandler: is scrolling";
#endif
    // let's ignore the state atm
    // state = SCROLLING;

    stateTime = DateHelper::currentTimeMillis();
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener] : listeners) {
            if (listener->onScroll(position, delta)) {
                break;
            }
        }
    }
}

void DefaultTouchHandler::handleTouchCancel() {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    state = IDLE;
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            listener->clearTouch();
        }
    }
    stateTime = DateHelper::currentTimeMillis();
}

void DefaultTouchHandler::handleHover(Vec2F position) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state != IDLE) {
        return;
    }

    stateTime = DateHelper::currentTimeMillis();
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onHover(position)) {
                break;
            }
        }
    }
}

void DefaultTouchHandler::handleHoverComplete() {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state != IDLE) {
        return;
    }

    stateTime = DateHelper::currentTimeMillis();
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onHoverComplete()) {
                break;
            }
        }
    }
}

void DefaultTouchHandler::handleTwoFingerDown() {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state == ONE_FINGER_MOVING) {
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onMoveComplete()) {
                    break;
                }
            }
        }
    }
    state = TWO_FINGER_DOWN;
    stateTime = DateHelper::currentTimeMillis();
    auto strongScheduler = scheduler.lock();
    if (strongScheduler) {
        strongScheduler->addTask(std::make_shared<LambdaTask>(
                                                              TaskConfig("DefaultTouchHandler_longPress", LONG_PRESS_TIMEOUT, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                                                              [this] { checkState(); }));
    }
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            listener->clearTouch();
        }
    }
}

void DefaultTouchHandler::handleTwoFingerMove(std::tuple<Vec2F, Vec2F> oldPointer, std::tuple<Vec2F, Vec2F> newpointer,
                                              const std::shared_ptr<TouchInterface> &firstListener) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state == ONE_FINGER_MOVING) {
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onMoveComplete()) {
                    break;
                }
            }
        }
    }
    if (multiTouchMoved(oldPointer, newpointer, clickDistancePx)) {
        state = TWO_FINGER_MOVING;
        stateTime = DateHelper::currentTimeMillis();
    }
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        // The direct-touch recognizer has already offered the movement to the listeners ahead of firstListener.
        bool reached = !firstListener;
        for (auto &[index, listener]: listeners) {
            reached = reached || listener == firstListener;
            if (!reached) {
                continue;
            }
            if (listener->onTwoFingerMove({std::get<0>(oldPointer), std::get<1>(oldPointer)},
                                          {std::get<0>(newpointer), std::get<1>(newpointer)})) {
                break;
            }
        }
    }
}

// Higher-priority listeners keep their two-finger consumption semantics: they see the raw movement
// before the tilt-capable camera and can claim the gesture. Returns true when one of them consumed it.
bool DefaultTouchHandler::offerTwoFingerMoveAheadOfTiltTarget(const std::tuple<Vec2F, Vec2F> &oldPointer,
                                                              const std::tuple<Vec2F, Vec2F> &newPointer) {
    std::lock_guard<std::recursive_mutex> lock(listenerMutex);
    for (auto &[index, listener] : listeners) {
        if (listener == tiltListener) {
            return false;
        }
        if (listener->onTwoFingerMove({std::get<0>(oldPointer), std::get<1>(oldPointer)},
                                      {std::get<0>(newPointer), std::get<1>(newPointer)})) {
            return true;
        }
    }
    return false;
}

void DefaultTouchHandler::handleTwoFingerUp(std::tuple<Vec2F, Vec2F> doubleTouchPointer) {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state != TWO_FINGER_DOWN) {
        state = ONE_FINGER_AFTER_TWO;
        stateTime = DateHelper::currentTimeMillis();
        auto strongScheduler = scheduler.lock();
        if (strongScheduler) {
            strongScheduler->addTask(std::make_shared<LambdaTask>(
                                                                  TaskConfig("DefaultTouchHandler_oneFingerAfterTwo", TWO_FINGER_TOUCH_TIMEOUT, TaskPriority::NORMAL, ExecutionEnvironment::GRAPHICS),
                                                                  [this] { checkState(); }));
        }
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onTwoFingerMoveComplete()) {
                    break;
                }
            }
        }
    }
}

void DefaultTouchHandler::handleMoreThanTwoFingers() {

    std::lock_guard<std::recursive_mutex> lock(stateMutex);

    if (state == ONE_FINGER_MOVING) {
        {
            std::lock_guard<std::recursive_mutex> lock(listenerMutex);
            for (auto &[index, listener]: listeners) {
                if (listener->onMoveComplete()) {
                    break;
                }
            }
        }
    }
    state = IDLE;
    stateTime = DateHelper::currentTimeMillis();
    {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            listener->clearTouch();
        }
    }
}

void DefaultTouchHandler::checkState() {

    bool onClickConfirmed = false;
    bool onLongPress = false;

    { // begin lock stateMutex
        std::lock_guard<std::recursive_mutex> lock(stateMutex);

        if (state == ONE_FINGER_UP_AFTER_CLICK && stateTime <= DateHelper::currentTimeMillis() - DOUBLE_TAP_TIMEOUT) {
#ifdef ENABLE_TOUCH_LOGGING
            LogDebug <<= "TouchHandler: confirmed click detected";
#endif
            onClickConfirmed = true;
            state = IDLE;
            stateTime = DateHelper::currentTimeMillis();
        } else if (state == ONE_FINGER_DOWN && stateTime <= DateHelper::currentTimeMillis() - LONG_PRESS_TIMEOUT) {
#ifdef ENABLE_TOUCH_LOGGING
            LogDebug <<= "TouchHandler: long press detected";
#endif
            onLongPress = true;
            state = ONE_FINGER_MOVING; // prevents further single click and allows to transition from long press to moving
            stateTime = DateHelper::currentTimeMillis();
        } else if (state == TWO_FINGER_DOWN && stateTime <= DateHelper::currentTimeMillis() - LONG_PRESS_TIMEOUT) {
            state = TWO_FINGER_MOVING;
            stateTime = DateHelper::currentTimeMillis();
        }
        else if (state == ONE_FINGER_AFTER_TWO && stateTime <= DateHelper::currentTimeMillis() - TWO_FINGER_TOUCH_TIMEOUT) {
            state = IDLE;
            stateTime = DateHelper::currentTimeMillis();
        }
    } // end lock stateMutex

    if (onClickConfirmed) {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onClickConfirmed(touchPosition)) {
                break;
            }
        }
    }
    else if (onLongPress) {
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (auto &[index, listener]: listeners) {
            if (listener->onLongPress(touchPosition)) {
                break;
            }
        }
    }
}

// Direct UP events contain remaining fingers. Synthetic/legacy events keep their
// old contract and never enter tilt recognition.
bool DefaultTouchHandler::handleDirectTouch(const TouchEvent &event) {
    if (!event.directTouchScale)
        return false;
    const auto reset = [&] {
        directTilt.reset();
        tiltTarget.reset();
        tiltListener.reset();
        forwardedDirectPoints.reset();
        directPair = false;
        directDelegated = false;
    };
    if (event.touchAction == TouchAction::CANCEL) {
        handleTouchCancel();
        reset();
        suppressDirectTouches = false;
        return true;
    }
    if (suppressDirectTouches) {
        if (event.pointers.empty())
            suppressDirectTouches = false;
        return true;
    }
    if (event.touchAction == TouchAction::UP) {
        if (directPair) {
            if (directDelegated || !directTilt || !directTilt->hasTilt) {
                if (state == TWO_FINGER_DOWN)
                    handleTouchUp();
                else
                    handleTwoFingerUp(oldPointer);
            }
            handleTouchCancel();
            suppressDirectTouches = !event.pointers.empty();
        } else
            handleTouchUp();
        reset();
        return true;
    }
    if (event.touchAction == TouchAction::DOWN && event.pointers.size() > 2) {
        handleTouchCancel();
        reset();
        suppressDirectTouches = true;
        return true;
    }
    if (event.touchAction == TouchAction::DOWN && event.pointers.size() == 2) {
        handleTwoFingerDown();
        reset();
        directPair = true;
        directScale = *event.directTouchScale;
        pointer = oldPointer = directRawPointer = {event.pointers[0], event.pointers[1]};
        if (!std::isfinite(directScale) || directScale <= 0)
            return true;
        std::lock_guard<std::recursive_mutex> lock(listenerMutex);
        for (const auto &entry : listeners) {
            const auto target = std::dynamic_pointer_cast<TiltGestureTarget>(entry.listener);
            if (target && target->isTiltGestureEnabled()) {
                tiltTarget = target;
                tiltListener = entry.listener;
                break;
            }
        }
        if (tiltTarget) {
            directTilt.emplace(TwoFingerTiltGesture::Points{event.pointers[0] / directScale, event.pointers[1] / directScale});
        }
        return true;
    }
    if (!directTilt || event.touchAction != TouchAction::MOVE || event.pointers.size() != 2)
        return false;
    const std::tuple<Vec2F, Vec2F> rawPointer{event.pointers[0], event.pointers[1]};
    // A listener ahead of the camera claimed this gesture: it keeps receiving the raw movement,
    // exactly as without tilt recognition, and the camera neither tilts nor transforms.
    if (directDelegated) {
        oldPointer = directRawPointer;
        pointer = directRawPointer = rawPointer;
        handleTwoFingerMove(oldPointer, pointer);
        return true;
    }
    // A camera mode/limit change ends recognition without replaying buffered movement.
    if (!tiltTarget->isTiltGestureEnabled()) {
        handleTouchCancel();
        reset();
        suppressDirectTouches = true;
        return true;
    }
    const auto previousMode = directTilt->mode;
    const auto mode = directTilt->update({event.pointers[0] / directScale, event.pointers[1] / directScale});
    if (mode == TwoFingerTiltGesture::Mode::Pending)
        return true;
    if (offerTwoFingerMoveAheadOfTiltTarget(directRawPointer, rawPointer)) {
        directDelegated = true;
        oldPointer = directRawPointer;
        pointer = directRawPointer = rawPointer;
        state = TWO_FINGER_MOVING;
        stateTime = DateHelper::currentTimeMillis();
        return true;
    }
    directRawPointer = rawPointer;
    if (mode == TwoFingerTiltGesture::Mode::Tilt) {
        if (previousMode != mode)
            handleTouchCancel();
    } else {
        const auto old = forwardedDirectPoints.value_or(directTilt->start);
        const auto next = directTilt->transformPoints;
        if (old[0].x != next[0].x || old[0].y != next[0].y || old[1].x != next[1].x || old[1].y != next[1].y) {
            oldPointer = {old[0] * directScale, old[1] * directScale};
            pointer = {next[0] * directScale, next[1] * directScale};
            handleTwoFingerMove(oldPointer, pointer, tiltListener);
            forwardedDirectPoints = next;
        }
    }
    // Once recognition has responded, lifting must not turn a small transform
    // into a two-finger tap merely because it stayed below the generic tap slop.
    state = TWO_FINGER_MOVING;
    stateTime = DateHelper::currentTimeMillis();
    if (directTilt->tiltDelta)
        tiltTarget->applyTiltGesture(*directTilt->tiltDelta);
    return true;
}
