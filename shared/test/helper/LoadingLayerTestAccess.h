#pragma once

#include "Tiled2dMapVectorLayer.h"
#include "Tiled2dMapVectorSourceTileDataManager.h"

class LoadingLayerTestAccess {
public:
    static auto lockRenderPasses(Tiled2dMapVectorLayer &layer) {
        return std::unique_lock<std::recursive_mutex>(layer.renderPassMutex);
    }
    static bool hasRenderSource(const Tiled2dMapVectorLayer &layer, const std::string &source) {
        return layer.sourceRenderDescriptionMap.count(source) != 0;
    }
    static void setManager(Tiled2dMapVectorLayer &layer, const Actor<Tiled2dMapVectorSourceTileDataManager> &manager) {
        layer.sourceDataManagers["probe"] = manager;
    }
    static bool canLockStyle(Tiled2dMapVectorLayer &layer) {
        std::unique_lock<std::recursive_mutex> lock(layer.mapDescriptionMutex, std::try_to_lock);
        return lock.owns_lock();
    }
    static void notifyReady(Tiled2dMapVectorLayer &layer) { layer.updateReadyStateListenerIfNeeded(); }
    static bool setupComplete(const Tiled2dMapVectorLayer &layer) { return layer.setupReady; }
    static auto symbolManager(const Tiled2dMapVectorLayer &layer, const std::string &source) {
        return layer.symbolSourceDataManagers.at(source).unsafe();
    }
    static auto managers(const Tiled2dMapVectorLayer &layer) { return layer.sourceDataManagers; }
};
