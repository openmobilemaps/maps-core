/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#include "TriangleMeshProjection.h"
#include "CameraDepthRange.h"
#include "Matrix.h"
#include "Vec3DHelper.h"
#include "VectorHelper.h"
#include <algorithm>
#include <cmath>

namespace TriangleMeshProjection {

namespace {
constexpr double kEarthRadiusMeters = CameraDepthRange::earthRadiusMeters;
// Submillimetre in world space; the usual camera near plane clips a mesh close to the eye.
constexpr double kMinNearPlaneEarthRadii = 1e-10;
}

std::optional<CameraAxes> cameraAxes(const MapCamera3d::RenderState &camera) {
    const auto &view = camera.viewMatrix;
    if (view.size() != 16) {
        return std::nullopt;
    }
    return CameraAxes{
        Vec3DHelper::normalize(Vec3D(view[0], view[4], view[8])),
        Vec3DHelper::normalize(Vec3D(view[1], view[5], view[9])),
        Vec3DHelper::normalize(Vec3D(-view[2], -view[6], -view[10])),
        camera.origin + camera.cameraPosition,
    };
}

std::vector<float> localVpMatrix(const MapCamera3d::RenderState &camera,
                                 const std::vector<CameraCentricBounds> &boundsList, float marginMeters) {
    if (boundsList.empty() || camera.viewMatrix.size() != 16 || camera.projectionMatrix.size() != 16) {
        return camera.viewProjectionMatrix;
    }

    double minViewZ = 0.0;
    double maxViewZ = 0.0;
    bool hasViewZRange = false;
    for (const auto &bounds : boundsList) {
        const double xs[2] = {bounds.min.x, bounds.max.x};
        const double ys[2] = {bounds.min.y, bounds.max.y};
        const double zs[2] = {bounds.min.z, bounds.max.z};
        for (const double x : xs) {
            for (const double y : ys) {
                for (const double z : zs) {
                    const Vec4D view = Matrix::multiply(
                        camera.viewMatrix,
                        Vec4D(x + bounds.originOffset.x, y + bounds.originOffset.y, z + bounds.originOffset.z, 1.0));
                    const double viewZ = view.w != 0.0 ? view.z / view.w : view.z;
                    if (!std::isfinite(viewZ)) {
                        continue;
                    }
                    if (!hasViewZRange) {
                        minViewZ = maxViewZ = viewZ;
                        hasViewZRange = true;
                    } else {
                        minViewZ = std::min(minViewZ, viewZ);
                        maxViewZ = std::max(maxViewZ, viewZ);
                    }
                }
            }
        }
    }
    if (!hasViewZRange) {
        return camera.viewProjectionMatrix;
    }

    const double baseMargin = std::max(0.0, static_cast<double>(marginMeters)) / kEarthRadiusMeters;
    const double margin = std::max(baseMargin, std::max(0.0, maxViewZ - minViewZ) * 0.02);
    const double nearPlane = std::max(kMinNearPlaneEarthRadii, -maxViewZ - margin);
    const double farPlane = std::max(-minViewZ + margin, nearPlane + std::max(baseMargin, 1e-6));
    if (!std::isfinite(nearPlane) || !std::isfinite(farPlane)) {
        return camera.viewProjectionMatrix;
    }

    // Keep the camera's optics, including orbit padding and asymmetric pose intrinsics.
    // Oblique and non-perspective projections retain their original clipping instead.
    std::vector<double> projection(camera.projectionMatrix.begin(), camera.projectionMatrix.end());
    if (projection[2] != 0.0 || projection[6] != 0.0) {
        return camera.viewProjectionMatrix;
    }
    CameraDepthRange depthRange{nearPlane * kEarthRadiusMeters, farPlane * kEarthRadiusMeters};
#ifdef __APPLE__
    const bool supportsLocalDepth = depthRange.applyToProjection(projection, true);
#else
    const bool supportsLocalDepth = depthRange.applyToProjection(projection, false);
#endif
    if (!supportsLocalDepth) {
        return camera.viewProjectionMatrix;
    }

    const auto localProjection = VectorHelper::convertToFloat(projection);
    std::vector<float> localVp(16, 0.0f);
    Matrix::multiplyMM(localVp, 0, localProjection, 0, camera.viewMatrix, 0);
    return localVp;
}

} // namespace TriangleMeshProjection
