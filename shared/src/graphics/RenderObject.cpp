/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "RenderObject.h"

RenderObject::RenderObject(std::shared_ptr<::GraphicsObjectInterface> graphicsObject)
    : graphicsObject(graphicsObject) {}

RenderObject::RenderObject(std::shared_ptr<::GraphicsObjectInterface> graphicsObject,
                           std::shared_ptr<::MaskingObjectInterface> maskingObject)
    : graphicsObject(graphicsObject)
    , maskingObject(maskingObject) {}

RenderObject::RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject, bool isScreenSpace): graphicsObject(graphicsObject), screenSpaceCoords(isScreenSpace) {}

RenderObject::RenderObject(std::shared_ptr<::GraphicsObjectInterface> graphicsObject, std::vector<float> modelMatrix)
    : graphicsObject(graphicsObject)
    , customModelMatrixSet(true)
    , modelMatrix(modelMatrix) {}

RenderObject::RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject,
                           const std::shared_ptr<std::vector<float>> &vpMatrixRef)
    : graphicsObject(graphicsObject)
    , customVpMatrixRef(vpMatrixRef) {}

std::shared_ptr<::GraphicsObjectInterface> RenderObject::getGraphicsObject() { return graphicsObject; }

std::shared_ptr<::MaskingObjectInterface> RenderObject::getMaskingObject() { return maskingObject; }

bool RenderObject::hasCustomModelMatrix() {
    return customModelMatrixSet.load(std::memory_order_acquire);
}

std::vector<float> RenderObject::getCustomModelMatrix() {
    std::lock_guard<std::mutex> lock(modelMatrixMutex);
    return modelMatrix;
}

void RenderObject::setCustomModelMatrix(std::vector<float> matrix) {
    std::lock_guard<std::mutex> lock(modelMatrixMutex);
    modelMatrix = std::move(matrix);
    customModelMatrixSet.store(modelMatrix.size() == 16, std::memory_order_release);
}

bool RenderObject::isScreenSpaceCoords() { return screenSpaceCoords; }

void RenderObject::setHidden(bool _hidden) {
    hidden = _hidden;
}

bool RenderObject::isHidden() {
    return hidden;
}

bool RenderObject::hasCustomVpMatrix() {
    return customVpMatrixRef != nullptr && customVpMatrixRef->size() == 16;
}

int64_t RenderObject::getCustomVpMatrixPointer() {
    return hasCustomVpMatrix() ? reinterpret_cast<int64_t>(customVpMatrixRef->data()) : 0;
}
