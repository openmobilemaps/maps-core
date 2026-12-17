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

#include <atomic>
#include <mutex>
#include <vector>
#include "RenderObjectInterface.h"
#include "GraphicsObjectInterface.h"

class RenderObject : public RenderObjectInterface {
public:
    RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject);

    RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject,
                 const std::shared_ptr<::MaskingObjectInterface> maskingObject);

    RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject, bool isScreenSpace);

    RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject, std::vector<float> modelMatrix);

    RenderObject(const std::shared_ptr<::GraphicsObjectInterface> graphicsObject,
                 const std::shared_ptr<std::vector<float>> &vpMatrixRef);

    virtual std::shared_ptr<::GraphicsObjectInterface> getGraphicsObject() override;

    virtual std::shared_ptr<::MaskingObjectInterface> getMaskingObject() override;

    virtual bool hasCustomModelMatrix() override;

    virtual std::vector<float> getCustomModelMatrix() override;

    void setCustomModelMatrix(std::vector<float> matrix);

    virtual bool isScreenSpaceCoords() override;

    virtual void setHidden(bool hidden) override;

    virtual bool isHidden() override;

    bool hasCustomVpMatrix();

    int64_t getCustomVpMatrixPointer();

private:
    std::shared_ptr<GraphicsObjectInterface> graphicsObject;
    std::shared_ptr<MaskingObjectInterface> maskingObject;
    std::atomic<bool> customModelMatrixSet{false};
    bool screenSpaceCoords = false;
    std::vector<float> modelMatrix;
    std::mutex modelMatrixMutex;
    std::shared_ptr<std::vector<float>> customVpMatrixRef;
    bool hidden = false;
};
