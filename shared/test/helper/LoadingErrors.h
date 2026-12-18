#pragma once

#include "ErrorManagerListener.h"
#include "TiledLayerError.h"
#include <functional>

class LoadingErrors : public ErrorManagerListener {
public:
    std::vector<TiledLayerError> errors;
    int notifications = 0;
    std::function<void()> onChange;
    void onTiledLayerErrorStateChanged(const std::vector<TiledLayerError> &value) override {
        errors = value;
        ++notifications;
        if (onChange) onChange();
    }
};
