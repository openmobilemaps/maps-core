#pragma once

#include "Tiled2dMapVectorSourceVectorTileDataManager.h"
#include <functional>

class LoadingLockProbeManager final : public Tiled2dMapVectorSourceVectorTileDataManager {
public:
    using Tiled2dMapVectorSourceVectorTileDataManager::Tiled2dMapVectorSourceVectorTileDataManager;
    std::function<void()> probe;
    LayerReadyState isReadyToRenderOffscreen() override {
        if (probe) probe();
        return LayerReadyState::READY;
    }
    void clear() override { if (probe) probe(); }
};
