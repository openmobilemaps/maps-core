/*
 * Copyright (c) 2026 Ubique Innovation AG <https://www.ubique.ch>
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "MapCamera3d.h"
#include <optional>
#include <vector>

namespace TriangleMeshProjection {

struct CameraCentricBounds {
    Vec3D min;
    Vec3D max;
    Vec3D originOffset;
};

struct CameraAxes {
    Vec3D right;
    Vec3D up;
    Vec3D forward;
    Vec3D eyeWorld;
};

std::optional<CameraAxes> cameraAxes(const MapCamera3d::RenderState &camera);

std::vector<float> localVpMatrix(const MapCamera3d::RenderState &camera,
                                 const std::vector<CameraCentricBounds> &boundsList, float marginMeters);

} // namespace TriangleMeshProjection
