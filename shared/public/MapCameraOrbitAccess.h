#pragma once

#include "Coord.h"
#include <memory>
#include <optional>
#include <string>

class MapCamera3dInterface;

// Internal C++ state in the normal camera's zoom units. Not a binding API.
struct MapCameraOrbitState {
    Coord focus;
    double rotationDegrees, pitchDegrees, zoom;
    std::string ownerKey;
};

// Owning-map-thread access for fixed-pivot interaction. Bounds and placement
// belong to the native camera; gesture state can be constrained during pose/AR
// without writing to that externally controlled camera.
class MapCameraOrbitAccess {
public:
    virtual ~MapCameraOrbitAccess() = default;
    static std::shared_ptr<MapCameraOrbitAccess> fromCamera(const std::shared_ptr<MapCamera3dInterface> &camera);
    virtual std::optional<MapCameraOrbitState> captureOrbitState() = 0;
    virtual bool ownsOrbitState(const std::string &owner, const MapCameraOrbitState &expected) = 0;
    virtual bool constrainOrbitState(MapCameraOrbitState &state) = 0;
    virtual void adjustOrbitState(MapCameraOrbitState &state, double rotationDelta, double pitchDelta, double zoomScale) = 0;
    // Compare the captured owner/state and apply atomically; a takeover between
    // capture and application must leave the new owner's camera untouched.
    virtual bool applyOrbitState(MapCameraOrbitState &state, const std::string &owner,
                                 const MapCameraOrbitState &expected, bool userInteraction = false) = 0;
    // Restore explicitly configured limits after a route releases the camera.
    // Keep the final zoom even when it lies outside those limits.
    virtual void restoreZoomLimitsPreservingView(double minZoom, double maxZoom) = 0;
};
