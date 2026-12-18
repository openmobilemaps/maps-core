#pragma once

#include "Tiled2dMapReadyStateListener.h"
#include <vector>

class LoadingStates : public Tiled2dMapReadyStateListener {
public:
    std::vector<LayerReadyState> states;
    void stateUpdate(LayerReadyState state) override { states.push_back(state); }
};
