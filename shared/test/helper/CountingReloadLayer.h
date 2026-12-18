#pragma once

#include "SimpleLayerInterface.h"
#include "MapInterface.h"
#include <functional>

class CountingReloadLayer : public SimpleLayerInterface {
public:
    int reloads = 0;
    std::shared_ptr<NetworkMonitorInterface> monitor;
    std::function<void()> onReload;
    void forceReload() override {
        ++reloads;
        if (onReload) onReload();
    }
    void onAdded(const std::shared_ptr<MapInterface> &map, int32_t) override { monitor = map->getNetworkMonitor(); }
};
