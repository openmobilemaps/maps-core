#pragma once

#include <algorithm>
#include <cmath>

// Shared by the native camera projection and metre-based camera planning.
// Point interaction uses native zoom directly and needs no distance conversion.
namespace MapCameraOrbitMath {
constexpr double fieldOfViewDegrees = 42;
constexpr double radians = 0.017453292519943295;
inline double zoomForDistance(double metres, double width, double ppi, double horizontalFov = fieldOfViewDegrees) {
    return 2 * metres * std::tan(horizontalFov / 2 * radians) * (ppi / .0254) / std::max(1.0, width);
}
inline double distanceForZoom(double zoom, double width, double ppi, double horizontalFov = fieldOfViewDegrees) {
    return (zoom * width / (ppi / .0254) / 2) / std::tan(horizontalFov / 2 * radians);
}
} // namespace MapCameraOrbitMath
