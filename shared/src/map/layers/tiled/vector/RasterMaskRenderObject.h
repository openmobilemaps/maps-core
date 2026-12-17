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

#include "IndexedGeometryInterface.h"
#include "RenderObject.h"

class RasterMaskRenderObject final : public RenderObject {
public:
    RasterMaskRenderObject(const std::shared_ptr<GraphicsObjectInterface> &graphicsObject,
                           const std::shared_ptr<MaskingObjectInterface> &maskingObject,
                           const std::shared_ptr<IndexedGeometryInterface> &geometry)
        : RenderObject(graphicsObject, maskingObject), geometry(geometry) {}

    const std::shared_ptr<IndexedGeometryInterface> geometry;
};
