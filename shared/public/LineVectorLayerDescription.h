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

#include <algorithm>
#include <cmath>
#include <array>
#include "Color.h"
#include "GeoJsonTypes.h"
#include "ColorUtil.h"
#include "LineCapType.h"
#include "FeatureValueEvaluator.h"
#include "LineJoinType.h"
#include "VectorLayerDescription.h"

class LineVectorStyle {
  public:
    // Geometry orientation is a layer-wide layout option.
    bool lineVertical = false;
    FeatureValueEvaluator<double> lineAnchorEvaluator{nullptr};
    FeatureValueEvaluator<double> lineVerticalFadeEvaluator{nullptr};
    LineVectorStyle(std::shared_ptr<Value> lineColor = nullptr, std::shared_ptr<Value> lineOpacity = nullptr,
                    std::shared_ptr<Value> lineWidth = nullptr, std::shared_ptr<Value> lineGapWidth = nullptr,
                    std::shared_ptr<Value> lineDashArray = nullptr, std::shared_ptr<Value> lineBlur = nullptr,
                    std::shared_ptr<Value> lineCap = nullptr, std::shared_ptr<Value> lineJoin = nullptr,
                    std::shared_ptr<Value> lineOffset = nullptr, std::shared_ptr<Value> blendMode = nullptr,
                    std::shared_ptr<Value> lineDotted = nullptr, std::shared_ptr<Value> lineDottedSkew = nullptr,
                    std::shared_ptr<Value> lineDashFade = nullptr, std::shared_ptr<Value> lineDashAnimationSpeed = nullptr,
                    std::shared_ptr<Value> lineGradient = nullptr, std::shared_ptr<Value> lineTrimOffset = nullptr,
                    std::shared_ptr<Value> lineTrimColor = nullptr, std::shared_ptr<Value> lineTrimFade = nullptr)
        : lineGradient(lineGradient)
        , lineTrimOffsetEvaluator(lineTrimOffset)
        , lineTrimColorEvaluator(lineTrimColor)
        , lineTrimFadeEvaluator(lineTrimFade)
        , lineColorEvaluator(lineColor)
        , lineOpacityEvaluator(lineOpacity)
        , lineWidthEvaluator(lineWidth)
        , lineGapWidthEvaluator(lineGapWidth)
        , lineDashArrayEvaluator(lineDashArray)
        , lineDashFadeEvaluator(lineDashFade)
        , lineDashAnimationSpeedEvaluator(lineDashAnimationSpeed)
        , lineBlurEvaluator(lineBlur)
        , lineCapEvaluator(lineCap)
        , lineJoinEvaluator(lineJoin)
        , lineOffsetEvaluator(lineOffset)
        , blendModeEvaluator(blendMode)
        , lineDottedEvaluator(lineDotted)
        , lineDottedSkewEvaluator(lineDottedSkew) {}

    LineVectorStyle(LineVectorStyle &style)
        : lineVertical(style.lineVertical)
        , lineAnchorEvaluator(style.lineAnchorEvaluator)
        , lineVerticalFadeEvaluator(style.lineVerticalFadeEvaluator)
        , lineGradient(style.lineGradient)
        , lineTrimOffsetEvaluator(style.lineTrimOffsetEvaluator)
        , lineTrimColorEvaluator(style.lineTrimColorEvaluator)
        , lineTrimFadeEvaluator(style.lineTrimFadeEvaluator)
        , lineColorEvaluator(style.lineColorEvaluator)
        , lineOpacityEvaluator(style.lineOpacityEvaluator)
        , lineWidthEvaluator(style.lineWidthEvaluator)
        , lineGapWidthEvaluator(style.lineGapWidthEvaluator)
        , lineDashArrayEvaluator(style.lineDashArrayEvaluator)
        , lineDashFadeEvaluator(style.lineDashFadeEvaluator)
        , lineDashAnimationSpeedEvaluator(style.lineDashAnimationSpeedEvaluator)
        , lineBlurEvaluator(style.lineBlurEvaluator)
        , lineCapEvaluator(style.lineCapEvaluator)
        , lineJoinEvaluator(style.lineJoinEvaluator)
        , lineOffsetEvaluator(style.lineOffsetEvaluator)
        , blendModeEvaluator(style.blendModeEvaluator)
        , lineDottedEvaluator(style.lineDottedEvaluator)
        , lineDottedSkewEvaluator(style.lineDottedSkewEvaluator) {}

    UsedKeysCollection getUsedKeys() const {
        UsedKeysCollection usedKeys;
        std::shared_ptr<Value> values[] = {
            lineColorEvaluator.getValue(), lineOpacityEvaluator.getValue(),   lineWidthEvaluator.getValue(),
            lineGapWidthEvaluator.getValue(), lineBlurEvaluator.getValue(),  lineDashArrayEvaluator.getValue(),
            lineDashFadeEvaluator.getValue(),
            lineDashAnimationSpeedEvaluator.getValue(), lineCapEvaluator.getValue(), lineJoinEvaluator.getValue(),
            lineVerticalFadeEvaluator.getValue(), lineAnchorEvaluator.getValue(), lineOffsetEvaluator.getValue(), blendModeEvaluator.getValue(), lineDottedEvaluator.getValue(),    lineDottedSkewEvaluator.getValue(), lineGradient, lineTrimOffsetEvaluator.getValue(), lineTrimColorEvaluator.getValue(), lineTrimFadeEvaluator.getValue()};

        for (auto const &value : values) {
            if (!value)
                continue;
            auto const setKeys = value->getUsedKeys();
            usedKeys.includeOther(setKeys);
        }

        return usedKeys;
    };

    BlendMode getBlendMode(const EvaluationContext &context) {
        static const BlendMode defaultValue = BlendMode::NORMAL;
        return blendModeEvaluator.getResult(context, defaultValue).value;
    }

    Color getLineColor(const EvaluationContext &context) {
        static const Color defaultValue = ColorUtil::c(0, 0, 0, 1.0);
        return lineColorEvaluator.getResult(context, defaultValue).value;
    }

    double getLineOpacity(const EvaluationContext &context) {
        static const double defaultValue = 1.0;
        return lineOpacityEvaluator.getResult(context, defaultValue).value;
    }

    double getLineBlur(const EvaluationContext &context) {
        static const double defaultValue = 0.0;
        double value = lineBlurEvaluator.getResult(context, defaultValue).value;
        return value * context.dpFactor;
    }

    double getLineWidth(const EvaluationContext &context) {
        static const double defaultValue = 1.0;
        double value = lineWidthEvaluator.getResult(context, defaultValue).value;
        return value * context.dpFactor;
    }

    double getLineGapWidth(const EvaluationContext &context) {
        static const double defaultValue = 0.0;
        double value = lineGapWidthEvaluator.getResult(context, defaultValue).value;
        return value * context.dpFactor;
    }

    double getLineRenderedWidth(const EvaluationContext &context) {
        const double width = getLineWidth(context);
        const double gapWidth = getLineGapWidth(context);
        return gapWidth > 0.0 ? gapWidth + 2.0 * width : width;
    }

    std::vector<float> getLineDashArray(const EvaluationContext &context) {
        static const std::vector<float> defaultValue = {};
        return lineDashArrayEvaluator.getResult(context, defaultValue).value;
    }

    double getLineDashFade(const EvaluationContext &context) {
        static const double defaultValue = 0.0;
        return lineDashFadeEvaluator.getResult(context, defaultValue).value;
    }

    double getLineDashAnimationSpeed(const EvaluationContext &context) {
        static const double defaultValue = 0.0;
        return lineDashAnimationSpeedEvaluator.getResult(context, defaultValue).value;
    }

    LineCapType getLineCap(const EvaluationContext &context) {
        static const LineCapType defaultValue = LineCapType::BUTT;
        return lineCapEvaluator.getResult(context, defaultValue).value;
    }

    LineJoinType getLineJoin(const EvaluationContext &context) {
        static const LineJoinType defaultValue = LineJoinType::MITER;
        return lineJoinEvaluator.getResult(context, defaultValue).value;
    }

    double getLineOffset(const EvaluationContext &context) {
        static const double defaultValue = 0.0;
        double offset = lineOffsetEvaluator.getResult(context, defaultValue).value;
        return offset * context.dpFactor;
    }

    double getLineVerticalFade(const EvaluationContext &context) {
        const double value = lineVerticalFadeEvaluator.getResult(context, 0.0).value;
        return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
    }

    double getLineAnchor(const EvaluationContext &context) {
        const double value = lineAnchorEvaluator.getResult(context, 0.0).value;
        return std::isfinite(value) ? value : 0.0;
    }

    bool getLineDotted(const EvaluationContext &context) {
        static const bool defaultValue = false;
        return lineDottedEvaluator.getResult(context, defaultValue).value;
    }

    double getLineDottedSkew(const EvaluationContext &context) {
        static const bool defaultValue = 1.0;
        return lineDottedSkewEvaluator.getResult(context, defaultValue).value;
    }

    // Gradient, trim, dashed and dotted lines consume the along-line distance attributes.
    bool usesLineDistance() {
        return requiresLineMetrics() || lineDashArrayEvaluator.getValue() != nullptr || lineDashFadeEvaluator.getValue() != nullptr ||
               lineDashAnimationSpeedEvaluator.getValue() != nullptr || lineDottedEvaluator.getValue() != nullptr ||
               lineDottedSkewEvaluator.getValue() != nullptr;
    }

    bool isSimpleLine() {
        return !lineVertical && !lineVerticalFadeEvaluator.getValue() && !lineAnchorEvaluator.getValue() && !requiresLineMetrics() && lineBlurEvaluator.getValue() == nullptr && lineDashArrayEvaluator.getValue() == nullptr &&
               lineDashFadeEvaluator.getValue() == nullptr && lineDashAnimationSpeedEvaluator.getValue() == nullptr &&
               lineGapWidthEvaluator.getValue() == nullptr && lineOffsetEvaluator.getValue() == nullptr &&
               lineDottedEvaluator.getValue() == nullptr &&
               lineDottedSkewEvaluator.getValue() == nullptr;
    }

    bool supportsSource(const std::shared_ptr<GeoJSONVTInterface> &source) const {
        return !requiresLineMetrics() || (source && source->hasLineMetrics());
    }

    bool requiresLineMetrics() const { return lineGradient || lineTrimOffsetEvaluator.getValue(); }

    std::vector<float> getLineTrimOffset(const EvaluationContext &context) {
        auto range = lineTrimOffsetEvaluator.getResult(context, std::vector<float>{0.0f, 0.0f}).value;
        if (range.size() != 2 || !std::isfinite(range[0]) || !std::isfinite(range[1])) return {0.0f, 0.0f};
        return {std::clamp(range[0], 0.0f, 1.0f), std::clamp(range[1], 0.0f, 1.0f)};
    }

    std::array<float, 8> getLineTrim(const EvaluationContext &context) {
        std::array<float, 8> result{};
        if (!lineTrimOffsetEvaluator.getValue()) return result;
        const auto range = getLineTrimOffset(context);
        result[0] = range[0]; result[1] = range[1];
        const auto fade = lineTrimFadeEvaluator.getResult(context, std::vector<float>{0, 0}).value;
        if (fade.size() == 2) for (size_t i = 0; i < 2; ++i)
            result[2 + i] = std::isfinite(fade[i]) ? std::clamp(fade[i], 0.0f, 1.0f) : 0.0f;
        const auto color = lineTrimColorEvaluator.getResult(context, Color(0, 0, 0, 0)).value;
        result[4] = color.r * color.a; result[5] = color.g * color.a;
        result[6] = color.b * color.a; result[7] = color.a;
        return result;
    }

    std::shared_ptr<Value> lineGradient;
    FeatureValueEvaluator<std::vector<float>> lineTrimOffsetEvaluator;
    FeatureValueEvaluator<Color> lineTrimColorEvaluator;
    FeatureValueEvaluator<std::vector<float>> lineTrimFadeEvaluator;
    FeatureValueEvaluator<Color> lineColorEvaluator;
    FeatureValueEvaluator<double> lineOpacityEvaluator;
    FeatureValueEvaluator<double> lineBlurEvaluator;
    FeatureValueEvaluator<double> lineWidthEvaluator;
    FeatureValueEvaluator<double> lineGapWidthEvaluator;
    FeatureValueEvaluator<std::vector<float>> lineDashArrayEvaluator;
    FeatureValueEvaluator<double> lineDashFadeEvaluator;
    FeatureValueEvaluator<double> lineDashAnimationSpeedEvaluator;
    FeatureValueEvaluator<LineCapType> lineCapEvaluator;
    FeatureValueEvaluator<LineJoinType> lineJoinEvaluator;
    FeatureValueEvaluator<double> lineOffsetEvaluator;
    FeatureValueEvaluator<BlendMode> blendModeEvaluator;
    FeatureValueEvaluator<bool> lineDottedEvaluator;
    FeatureValueEvaluator<double> lineDottedSkewEvaluator;
};

class LineVectorLayerDescription : public VectorLayerDescription {
  public:
    VectorLayerType getType() override { return VectorLayerType::line; };
    LineVectorStyle style;
    float selectionSizeFactor;

    LineVectorLayerDescription(std::string identifier, std::string source, std::string sourceId, int minZoom, int maxZoom,
                               int sourceMinZoom, int sourceMaxZoom, std::shared_ptr<Value> filter, LineVectorStyle style,
                               std::optional<int32_t> renderPassIndex, std::shared_ptr<Value> interactable, bool multiselect,
                               bool selfMasked, float selectionSizeFactor)
        : VectorLayerDescription(identifier, source, sourceId, minZoom, maxZoom, sourceMinZoom, sourceMaxZoom, filter,
                                 renderPassIndex, interactable, multiselect, selfMasked)
        , style(style)
        , selectionSizeFactor(selectionSizeFactor) {};

    std::unique_ptr<VectorLayerDescription> clone() override {
        auto cloned = std::make_unique<LineVectorLayerDescription>(
            identifier, source, sourceLayer, minZoom, maxZoom, sourceMinZoom, sourceMaxZoom, filter ? filter->clone() : nullptr,
            style, renderPassIndex, interactable ? interactable->clone() : nullptr, multiselect, selfMasked, selectionSizeFactor);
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
