/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include "BackgroundGridLayer.h"
#include "GraphicsObjectInterface.h"
#include "MapInterface.h"
#include "RenderObject.h"
#include "RenderPass.h"

BackgroundGridLayer::BackgroundGridLayer(const Color &color)
    : color(color) {}

// SimpleLayerInterface

void BackgroundGridLayer::update() {
    if (grid && !isHidden) {
        grid->update();
    }
}

std::vector<std::shared_ptr<::RenderPassInterface>> BackgroundGridLayer::buildRenderPasses() {
    return (isHidden || !grid || !grid->hasGeometry()) ? std::vector<std::shared_ptr<::RenderPassInterface>>() : renderPasses;
}

void BackgroundGridLayer::onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t layerIndex) {
    this->mapInterface = mapInterface;
    grid = std::make_shared<BackgroundGridObject>(mapInterface, color);
    grid->setAlpha(alpha);
    generateRenderPass();
}

void BackgroundGridLayer::setPrimaryRenderTarget(const std::shared_ptr<::RenderTargetInterface> &target) {
    renderTarget = target;
    generateRenderPass();
}

void BackgroundGridLayer::generateRenderPass() {
    auto grid = this->grid;
    if (!grid) {
        return;
    }
    renderPasses = {std::make_shared<RenderPass>(
            RenderPassConfig(0, false, renderTarget, StencilBits::none, StencilBits::none, StencilBits::none, StencilBits::none),
            std::vector<std::shared_ptr<RenderObjectInterface>>{std::make_shared<RenderObject>(grid->getGraphicsObject())})};
}

void BackgroundGridLayer::onRemoved() {
    if (grid) {
        grid->clear();
    }
    grid = nullptr;
    renderPasses.clear();
    mapInterface = nullptr;
}

void BackgroundGridLayer::pause() {
    if (grid) {
        grid->clear();
    }
}

void BackgroundGridLayer::resume() {
    // geometry is rebuilt and set up on the next update()
}

void BackgroundGridLayer::hide() { isHidden = true; }

void BackgroundGridLayer::show() { isHidden = false; }

void BackgroundGridLayer::setAlpha(float alpha) {
    this->alpha = alpha;
    if (grid) {
        grid->setAlpha(alpha);
        invalidate();
    }
}

float BackgroundGridLayer::getAlpha() { return alpha; }

// BackgroundGridLayerInterface

std::shared_ptr<::LayerInterface> BackgroundGridLayer::asLayerInterface() { return shared_from_this(); }

void BackgroundGridLayer::setColor(const Color &color) {
    this->color = color;
    if (grid) {
        grid->setColor(color);
        invalidate();
    }
}

void BackgroundGridLayer::invalidate() {
    auto mapInterface = this->mapInterface;
    if (mapInterface) {
        mapInterface->invalidate();
    }
}
