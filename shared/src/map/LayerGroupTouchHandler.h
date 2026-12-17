#pragma once

#include "TouchHandlerInterface.h"
#include "TouchInterface.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

// One listener in the map's stack; child priorities remain local to the group.
class LayerGroupTouchHandler final : public TouchHandlerInterface, public TouchInterface {
public:
    explicit LayerGroupTouchHandler(const std::shared_ptr<TouchHandlerInterface> &parent) : parent(parent) {}

    void onTouchEvent(const TouchEvent &event) override {
        if (auto handler = parent.lock()) handler->onTouchEvent(event);
    }
    void insertListener(const std::shared_ptr<TouchInterface> &listener, int32_t index) override {
        std::lock_guard<std::mutex> lock(mutex);
        const auto position = std::find_if(listeners.begin(), listeners.end(),
            [index](const auto &entry) { return entry.index <= index; });
        listeners.insert(position, {index, listener});
    }
    void addListener(const std::shared_ptr<TouchInterface> &listener) override {
        std::lock_guard<std::mutex> lock(mutex);
        listeners.insert(listeners.begin(), {listeners.empty() ? 0 : listeners.front().index + 1, listener});
    }
    void removeListener(const std::shared_ptr<TouchInterface> &listener) override {
        std::lock_guard<std::mutex> lock(mutex);
        listeners.erase(std::remove_if(listeners.begin(), listeners.end(),
            [&](const auto &entry) { return entry.listener == listener; }), listeners.end());
    }
    void setEnabled(bool value) {
        if (enabled.exchange(value) && !value) clearTouch();
    }

    bool onTouchDown(const Vec2F &pos) override { return dispatch(&TouchInterface::onTouchDown, pos); }
    bool onClickUnconfirmed(const Vec2F &pos) override { return dispatch(&TouchInterface::onClickUnconfirmed, pos); }
    bool onClickConfirmed(const Vec2F &pos) override { return dispatch(&TouchInterface::onClickConfirmed, pos); }
    bool onDoubleClick(const Vec2F &pos) override { return dispatch(&TouchInterface::onDoubleClick, pos); }
    bool onLongPress(const Vec2F &pos) override { return dispatch(&TouchInterface::onLongPress, pos); }
    bool onHover(const Vec2F &pos) override { return dispatch(&TouchInterface::onHover, pos); }
    bool onHoverComplete() override { return dispatch(&TouchInterface::onHoverComplete); }
    bool onMove(const Vec2F &delta, bool confirmed, bool doubleClick) override {
        return dispatch(&TouchInterface::onMove, delta, confirmed, doubleClick);
    }
    bool onMoveComplete() override { return dispatch(&TouchInterface::onMoveComplete); }
    bool onOneFingerDoubleClickMoveComplete() override { return dispatch(&TouchInterface::onOneFingerDoubleClickMoveComplete); }
    bool onTwoFingerClick(const Vec2F &first, const Vec2F &second) override {
        return dispatch(&TouchInterface::onTwoFingerClick, first, second);
    }
    bool onTwoFingerMove(const std::vector<Vec2F> &oldPositions, const std::vector<Vec2F> &newPositions) override {
        return dispatch(&TouchInterface::onTwoFingerMove, oldPositions, newPositions);
    }
    bool onTwoFingerMoveComplete() override { return dispatch(&TouchInterface::onTwoFingerMoveComplete); }
    bool onScroll(const Vec2F &pos, float delta) override { return dispatch(&TouchInterface::onScroll, pos, delta); }
    void clearTouch() override {
        for (const auto &entry : snapshot()) entry.listener->clearTouch();
    }

private:
    struct Entry {
        int64_t index;
        std::shared_ptr<TouchInterface> listener;
    };
    std::vector<Entry> snapshot() {
        std::lock_guard<std::mutex> lock(mutex);
        return listeners;
    }
    template <typename Method, typename... Args>
    bool dispatch(Method method, const Args &...args) {
        if (!enabled) return false;
        // Callbacks may register/remove listeners or hide the group.
        for (const auto &entry : snapshot()) {
            if (!enabled) break;
            if (((*entry.listener).*method)(args...)) return true;
        }
        return false;
    }

    std::weak_ptr<TouchHandlerInterface> parent;
    std::mutex mutex;
    std::vector<Entry> listeners;
    std::atomic<bool> enabled{true};
};
