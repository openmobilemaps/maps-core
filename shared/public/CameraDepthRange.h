#pragma once

#include "LogarithmicDepthSettings.h"
#include "Vec3D.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

// A conservative Earth terrain envelope, including ocean trenches and mountains.
// Heights are relative to the renderer's spherical Earth, not the ellipsoid.
struct CameraDepthRange {
    static constexpr double earthRadiusMeters = 6378137.0;
    static constexpr double minimumTerrainMeters = -11000.0;
    static constexpr double maximumTerrainMeters = 10000.0;
    double nearMeters;
    double farMeters;

    static bool supportsAutomaticDepth(const std::vector<double> &projection) {
        return projection.size() == 16 && projection[3] == 0.0 && projection[7] == 0.0 &&
               projection[11] == -1.0 && projection[15] == 0.0;
    }

    LogarithmicDepthSettings logarithmicDepthSettings() const {
        return LogarithmicDepthSettings(true, nearMeters / earthRadiusMeters, farMeters / earthRadiusMeters);
    }

    static CameraDepthRange forCamera(const Vec3D &cameraWorld, const Vec3D &forward, const std::vector<double> &projection,
                                      double minimumTerrain = minimumTerrainMeters,
                                      double maximumTerrain = maximumTerrainMeters) {
        constexpr double minimumNear = 0.1;
        const double radius = std::hypot(cameraWorld.x, cameraWorld.y, cameraWorld.z) * earthRadiusMeters;
        const double inner = earthRadiusMeters + std::min(minimumTerrain, maximumTerrain);
        const double outer = earthRadiusMeters + std::max(minimumTerrain, maximumTerrain);
        // Include every viewport corner, including asymmetric AR intrinsics and map padding.
        const double x = (1.0 + std::abs(projection[8])) / std::max(1e-12, std::abs(projection[0]));
        const double y = (1.0 + std::abs(projection[9])) / std::max(1e-12, std::abs(projection[5]));
        const double cornerCosine = 1.0 / std::sqrt(1.0 + x * x + y * y);
        double near = std::max(minimumNear, (radius - outer) * cornerCosine * 0.99);
        // Longest unobstructed segment: camera tangent + mountain tangent to the inner sphere.
        // Below the envelope there is no opaque inner sphere in front of the camera.
        double far = radius + outer;
        if (radius >= inner) {
            far = std::sqrt((radius - inner) * (radius + inner)) + std::sqrt((outer - inner) * (outer + inner));
        }
        if (radius > 0.0) {
            const double inwardCosine = std::clamp(
                -(cameraWorld.x * forward.x + cameraWorld.y * forward.y + cameraWorld.z * forward.z) * earthRadiusMeters / radius,
                -1.0, 1.0);
            // The near support plane tightens nadir views without excluding off-axis terrain.
            near = std::max(near, (radius * inwardCosine - outer) * 0.99);
            // Support of the entire terrain sphere along camera forward (depth, not radial distance).
            far = std::min(far, radius * inwardCosine + outer);
            const double maxRayAngle = std::min(std::acos(-1.0), std::acos(inwardCosine) + std::acos(cornerCosine));
            const double leastInwardCosine = std::cos(maxRayAngle);
            const double discriminant = inner * inner - radius * radius * (1.0 - leastInwardCosine * leastInwardCosine);
            if (radius >= inner && leastInwardCosine > 0.0 && discriminant >= 0.0) {
                // All viewport rays hit the inner Earth. In downward views the horizon is irrelevant.
                const double distance =
                    (radius - inner) * (radius + inner) / (radius * leastInwardCosine + std::sqrt(discriminant));
                far = std::min(far, distance);
            }
        }
        // Small numerical reserve, rather than a multiplicative multi-Earth-radius range.
        return {near, std::max(near + 1.0, far * 1.001 + 10.0)};
    }

    // Round the depth coefficients outwards for the actual float GPU matrix. Otherwise a
    // mathematically sufficient far plane can move inwards when m[10] is rounded near -1.
    bool applyToProjection(std::vector<double> &projection, bool metal) const {
        // Automatic depth assumes the standard perspective divisor w = -z.
        // Preserve orthographic and other custom transforms, including their clipping planes.
        if (!supportsAutomaticDepth(projection)) {
            return false;
        }
        const double near = nearMeters / earthRadiusMeters;
        const double far = farMeters / earthRadiusMeters;
        const double a = metal ? -far / (far - near) : -(far + near) / (far - near);
        float roundedA = static_cast<float>(a);
        if (roundedA < a)
            roundedA = std::nextafter(roundedA, std::numeric_limits<float>::infinity());
        auto depthOffset = [&](float coefficient) {
            const double b = near * (metal ? double(coefficient) : double(coefficient) - 1.0);
            float roundedB = static_cast<float>(b);
            if (roundedB < b)
                roundedB = std::nextafter(roundedB, 0.0f);
            return roundedB;
        };
        float roundedB = depthOffset(roundedA);
        while (roundedA < -1.0f && double(roundedB) / (double(roundedA) + 1.0) < far) {
            roundedA = std::nextafter(roundedA, 0.0f);
            roundedB = depthOffset(roundedA);
        }
        projection[2] = 0.0;
        projection[6] = 0.0;
        projection[10] = roundedA;
        projection[14] = roundedB;
        return true;
    }
};
