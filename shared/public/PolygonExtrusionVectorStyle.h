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
#include "ColorUtil.h"
#include "FeatureValueEvaluator.h"
#include <algorithm>
#include <cmath>

class PolygonExtrusionVectorStyle {
public:
    PolygonExtrusionVectorStyle(std::shared_ptr<Value> color, std::shared_ptr<Value> opacity, std::shared_ptr<Value> blendMode)
        : fillColorEvaluator(color), fillOpacityEvaluator(opacity), blendModeEvaluator(blendMode) {}

    UsedKeysCollection getUsedKeys() const {
        UsedKeysCollection keys;
        for (const auto &value : {fillColorEvaluator.getValue(), fillOpacityEvaluator.getValue(),
                                 extrusionHeightEvaluator.getValue(), extrusionBaseEvaluator.getValue(),
                                 extrusionRadiusEvaluator.getValue(), extrusionScaleEvaluator.getValue(),
                                 extrusionRoundedRoofEvaluator.getValue(), extrusionGradientEvaluator.getValue(),
                                 extrusionHeightAlignmentEvaluator.getValue(), extrusionBaseAlignmentEvaluator.getValue(),
                                 extrusionLineWidthEvaluator.getValue(), extrusionPatternEvaluator.getValue()}) {
            if (value) keys.includeOther(value->getUsedKeys());
        }
        return keys;
    }

    BlendMode getBlendMode(const EvaluationContext &context) {
        return blendModeEvaluator.getResult(context, BlendMode::NORMAL).value;
    }

    Color getFillColor(const EvaluationContext &context) {
        return fillColorEvaluator.getResult(context, ColorUtil::c(0, 0, 0, 1.0)).value;
    }

    double getFillOpacity(const EvaluationContext &context) {
        return fillOpacityEvaluator.getResult(context, 1.0).value;
    }

    // Height and base are absolute distances above the ground, in metres.
    std::pair<double, double> getExtrusionHeights(const EvaluationContext &context) {
        double height = extrusionHeightEvaluator.getResult(context, 0.0).value;
        double base = extrusionBaseEvaluator.getResult(context, 0.0).value;
        height = std::isfinite(height) ? std::max(0.0, height) : 0.0;
        base = std::isfinite(base) ? std::clamp(base, 0.0, height) : 0.0;
        double scale = extrusionScaleEvaluator.getResult(context, 1.0).value;
        scale = std::isfinite(scale) ? std::max(0.0, scale) : 0.0;
        return {height * scale, base * scale};
    }

    double getExtrusionRadius(const EvaluationContext &context) {
        const double radius = extrusionRadiusEvaluator.getResult(context, 0.0).value;
        return std::isfinite(radius) ? std::clamp(radius, 0.0, 1.0) : 0.0;
    }

    bool hasPatternPotentially() const { return extrusionPatternEvaluator.getValue() != nullptr; }

    double getExtrusionLineWidth(const EvaluationContext &context) {
        const double width = extrusionLineWidthEvaluator.getResult(context, 0.0).value;
        return std::isfinite(width) ? std::max(0.0, width) : 0.0;
    }

    FeatureValueEvaluator<double> extrusionLineWidthEvaluator{nullptr};
    FeatureValueEvaluator<std::string> extrusionPatternEvaluator{nullptr};
    FeatureValueEvaluator<double> extrusionHeightEvaluator{nullptr};
    FeatureValueEvaluator<double> extrusionBaseEvaluator{nullptr};
    FeatureValueEvaluator<double> extrusionRadiusEvaluator{nullptr};
    FeatureValueEvaluator<double> extrusionScaleEvaluator{nullptr};
    FeatureValueEvaluator<bool> extrusionRoundedRoofEvaluator{nullptr};
    FeatureValueEvaluator<bool> extrusionGradientEvaluator{nullptr};
    FeatureValueEvaluator<std::string> extrusionHeightAlignmentEvaluator{nullptr};
    FeatureValueEvaluator<std::string> extrusionBaseAlignmentEvaluator{nullptr};

    FeatureValueEvaluator<Color> fillColorEvaluator;
    FeatureValueEvaluator<double> fillOpacityEvaluator;
    FeatureValueEvaluator<BlendMode> blendModeEvaluator;
};
