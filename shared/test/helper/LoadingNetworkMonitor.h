#pragma once

#include "NetworkMonitorInterface.h"
#include "NetworkMonitorListener.h"
#include <map>

// Single-threaded test provider.
class LoadingNetworkMonitor : public NetworkMonitorInterface {
public:
    std::optional<bool> getIsConnected() override { return connected; }
    int64_t addListener(const std::shared_ptr<NetworkMonitorListener> &listener) override {
        const auto id = ++nextId;
        listeners[id] = listener;
        listener->onNetworkChanged(connected);
        return id;
    }
    void removeListener(int64_t id) override { listeners.erase(id); }
    void update(bool value) {
        if (connected == value) return;
        connected = value;
        const auto snapshot = listeners;
        for (const auto &[id, listener] : snapshot) listener->onNetworkChanged(connected);
    }

private:
    std::optional<bool> connected;
    int64_t nextId = 0;
    std::map<int64_t, std::shared_ptr<NetworkMonitorListener>> listeners;
};
