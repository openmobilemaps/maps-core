#pragma once

#include <cstdint>
#include <memory>

class MapInterface;

// Internal C++ integration point. Updates run in MapScene::prepare, before the
// camera and layers. Registration/removal/requestUpdate may run on any thread.
class MapUpdateListener {
public:
    virtual ~MapUpdateListener() = default;
    // Return true only while another animation frame is needed.
    virtual bool onMapUpdate(double elapsedSeconds) = 0;
    virtual void onMapDestroyed() = 0;
};

class MapUpdateAccess {
public:
    virtual ~MapUpdateAccess() = default;
    static std::shared_ptr<MapUpdateAccess> fromMapInterface(const std::shared_ptr<MapInterface> &map);
    // Weak registration: the map never owns a controller. Zero means destroyed.
    virtual uint64_t addUpdateListener(const std::shared_ptr<MapUpdateListener> &listener) = 0;
    virtual void removeUpdateListener(uint64_t token) = 0;
    virtual void requestUpdate() = 0;
};
