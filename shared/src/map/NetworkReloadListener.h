/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "NetworkMonitorListener.h"
#include <functional>
#include <utility>

class NetworkReloadListener final : public NetworkMonitorListener {
public:
    explicit NetworkReloadListener(std::function<void()> reconnect) : reconnect(std::move(reconnect)) {}

    void onNetworkChanged(std::optional<bool> connected) override {
        const bool reconnected = previous == false && connected == true;
        previous = connected;
        if (reconnected) reconnect();
    }

private:
    // NetworkMonitorInterface serializes notifications, including registration snapshots.
    std::optional<bool> previous;
    std::function<void()> reconnect;
};
