#include "MapUpdateAccess.h"

#include "MapInterface.h"

// Offer in-module cast to ensure correct type info when calling from other modules
// (https://developer.android.com/ndk/guides/common-problems#rttiexceptions_not_working_across_library_boundaries).
// E.g. not needed when MapInterface and MapUpdateAccess contain a key function.
std::shared_ptr<MapUpdateAccess> MapUpdateAccess::fromMapInterface(const std::shared_ptr<MapInterface> &map) {
    return map ? std::dynamic_pointer_cast<MapUpdateAccess>(map) : nullptr;
}
