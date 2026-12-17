#include "TerrainElevationAccess.h"

#include "MapCamera3dInterface.h"

// Offer in-module cast to ensure correct type info when calling from other modules
// (https://developer.android.com/ndk/guides/common-problems#rttiexceptions_not_working_across_library_boundaries).
// E.g. not needed when MapCamera3dInterface and TerrainElevationAccess contain a key function.
std::shared_ptr<TerrainElevationAccess>
TerrainElevationAccess::fromCamera3dInterface(const std::shared_ptr<MapCamera3dInterface> &camera) {
    return camera ? std::dynamic_pointer_cast<TerrainElevationAccess>(camera) : nullptr;
}
