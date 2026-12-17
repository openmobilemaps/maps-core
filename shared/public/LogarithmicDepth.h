#pragma once

#include "LogarithmicDepthSettings.h"
#include <algorithm>
#include <cmath>

namespace LogarithmicDepth {

inline double normalized(const LogarithmicDepthSettings &settings, double cameraDistance) {
    if (!settings.enabled || settings.nearDistance <= 0.0 || settings.farDistance <= settings.nearDistance) {
        return 0.0;
    }
    const double distance = std::max(cameraDistance, settings.nearDistance);
    return std::clamp(std::log(distance / settings.nearDistance) /
                          std::log(settings.farDistance / settings.nearDistance),
                      0.0, 1.0);
}

inline double normalizedWithTolerance(const LogarithmicDepthSettings &settings, double cameraDistance,
                                      double cameraDistanceTolerance) {
    return normalized(settings, cameraDistance - std::max(cameraDistanceTolerance, 0.0));
}

inline double ndc(const LogarithmicDepthSettings &settings, double clipW, double conventionalNdcDepth) {
    if (!settings.enabled || clipW <= 0.0) {
        return conventionalNdcDepth;
    }
    const double depth = normalized(settings, clipW);
#ifdef __APPLE__
    return depth;
#else
    return depth * 2.0 - 1.0;
#endif
}

} // namespace LogarithmicDepth
