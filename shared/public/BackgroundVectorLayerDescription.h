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

#include "VectorLayerDescription.h"
#include "Color.h"
#include "ColorUtil.h"
#include <optional>

class BackgroundVectorStyle {
public:
    BackgroundVectorStyle(std::shared_ptr<Value> backgroundColor,
                          std::shared_ptr<Value> backgroundPattern,
                          std::shared_ptr<Value> blendMode,
                          std::shared_ptr<Value> backgroundGridColor = nullptr): backgroundColor(backgroundColor), backgroundPattern(backgroundPattern), blendMode(blendMode), backgroundGridColor(backgroundGridColor) {}

    UsedKeysCollection getUsedKeys() const {

        UsedKeysCollection usedKeys;
        std::shared_ptr<Value> values[] = {
                backgroundColor, backgroundPattern, blendMode, backgroundGridColor
        };

        for (auto const &value: values) {
            if (!value) continue;
            auto const keys = value->getUsedKeys();
            usedKeys.includeOther(keys);
        }

        return usedKeys;
    };

    BlendMode getBlendMode(const EvaluationContext &context) const {
        static const BlendMode defaultValue = BlendMode::NORMAL;
        return blendMode ? blendMode->evaluateOr(context, defaultValue) : defaultValue;
    }

    Color getColor(const EvaluationContext &context) {
        static const Color defaultValue = ColorUtil::c(0, 0, 0, 1.0);
        return backgroundColor ? backgroundColor->evaluateOr(context, defaultValue) : defaultValue;
    }

    std::string getPattern(const EvaluationContext &context) {
         static const std::string defaultValue = "";
         return backgroundPattern ? backgroundPattern->evaluateOr(context, defaultValue) : defaultValue;
     }

    /**
     * Colour of the placeholder grid drawn on top of the background, or nullopt to draw no grid.
     * Opting in through the style means a client only has to add the vector layer: the grid does
     * not have to be added, positioned below it and coloured to match by every app separately.
     */
    std::optional<Color> getGridColor(const EvaluationContext &context) const {
        static const Color defaultValue = ColorUtil::c(0, 0, 0, 0.0);
        if (!backgroundGridColor) {
            return std::nullopt;
        }
        return backgroundGridColor->evaluateOr(context, defaultValue);
    }

    std::shared_ptr<Value> backgroundColor;
    std::shared_ptr<Value> backgroundPattern;
    std::shared_ptr<Value> blendMode;
    std::shared_ptr<Value> backgroundGridColor;
};

class BackgroundVectorLayerDescription: public VectorLayerDescription {
public:
    VectorLayerType getType() override { return VectorLayerType::background; };
    BackgroundVectorStyle style;

    BackgroundVectorLayerDescription(std::string identifier,
                                     BackgroundVectorStyle style,
                                     std::optional<int32_t> renderPassIndex,
                                     std::shared_ptr<Value> interactable):
    VectorLayerDescription(identifier, "", "", 0, 0, 0, 0, nullptr, renderPassIndex, interactable, false, false),
    style(style) {};

    std::unique_ptr<VectorLayerDescription> clone() override {
        auto cloned = std::make_unique<BackgroundVectorLayerDescription>(identifier, style, renderPassIndex,
                                                                         interactable ? interactable->clone() : nullptr);
        copyRenderPassOptionsTo(*cloned);
        return cloned;
    }

    virtual UsedKeysCollection getUsedKeys() const override {
        UsedKeysCollection usedKeys;

        auto parentKeys = VectorLayerDescription::getUsedKeys();
        usedKeys.includeOther(parentKeys);

        auto styleKeys = style.getUsedKeys();
        usedKeys.includeOther(styleKeys);

        return usedKeys;
    };
};
