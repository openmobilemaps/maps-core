/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#pragma once

#include "PolygonMaskObject.h"

class Tiled2dMapLayerMaskWrapper {
public:
    Tiled2dMapLayerMaskWrapper(std::shared_ptr<PolygonMaskObject> maskObject, size_t polygonHash, int32_t meshSegments = 0)
        : maskObject(maskObject),
          graphicsObject(maskObject->getPolygonObject()->asGraphicsObject()),
          graphicsMaskObject(maskObject->getPolygonObject()->asMaskingObject()),
          polygonHash(polygonHash), meshSegments(meshSegments) {}

    Tiled2dMapLayerMaskWrapper(): maskObject(nullptr), graphicsObject(nullptr), graphicsMaskObject(nullptr), polygonHash(0) {}

    size_t getPolygonHash() const { return polygonHash; }
    int32_t getMeshSegments() const { return meshSegments; }
    std::shared_ptr<GraphicsObjectInterface> getGraphicsObject() const { return graphicsObject; }
    std::shared_ptr<MaskingObjectInterface> getGraphicsMaskObject() const { return graphicsMaskObject; }
    std::shared_ptr<PolygonMaskObject> getMaskObject() const { return maskObject; }

private:
    std::shared_ptr<PolygonMaskObject> maskObject;
    std::shared_ptr<GraphicsObjectInterface> graphicsObject;
    std::shared_ptr<MaskingObjectInterface> graphicsMaskObject;
    size_t polygonHash;
    int32_t meshSegments = 0;
};
