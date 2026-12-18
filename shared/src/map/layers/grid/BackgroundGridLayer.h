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

#include "BackgroundGridLayerInterface.h"
#include "BackgroundGridObject.h"
#include "Color.h"
#include "MapInterface.h"
#include "SimpleLayerInterface.h"

class BackgroundGridLayer : public SimpleLayerInterface,
                            public BackgroundGridLayerInterface,
                            public std::enable_shared_from_this<BackgroundGridLayer> {
  public:
    explicit BackgroundGridLayer(const Color &color);

    // SimpleLayerInterface

    void update() override;

    std::vector<std::shared_ptr<::RenderPassInterface>> buildRenderPasses() override;

    void onAdded(const std::shared_ptr<MapInterface> &mapInterface, int32_t layerIndex) override;

    void onRemoved() override;

    void pause() override;

    void resume() override;

    void hide() override;

    void show() override;

    void setAlpha(float alpha) override;

    float getAlpha() override;

    void setPrimaryRenderTarget(const std::shared_ptr<::RenderTargetInterface> &target) override;

    // BackgroundGridLayerInterface

    std::shared_ptr<::LayerInterface> asLayerInterface() override;

    void setColor(const Color &color) override;

  private:
    void generateRenderPass();

    void invalidate();

    std::shared_ptr<MapInterface> mapInterface;
    std::shared_ptr<BackgroundGridObject> grid;
    std::vector<std::shared_ptr<::RenderPassInterface>> renderPasses;

    Color color;
    float alpha = 1.0f;
    bool isHidden = false;
};
