#pragma once

#include <cmath>

namespace WebMercatorTessellation {
inline double y(double unitSphereTheta) {
    return std::log(std::tan((unitSphereTheta + M_PI) * 0.5));
}

inline double theta(double mercatorY) {
    return 2.0 * std::atan(std::exp(mercatorY)) - M_PI;
}

inline double interpolateTheta(double topTheta, double bottomTheta, double fraction) {
    return theta(y(topTheta) + fraction * (y(bottomTheta) - y(topTheta)));
}
}
