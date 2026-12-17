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

#include "Value.h"
#include "FeatureValueEvaluationResult.h"
#include "FeatureStateTransition.h"
#include <mutex>

template<class ResultType>
class FeatureValueEvaluator {
public:
    FeatureValueEvaluator(const std::shared_ptr<Value> &value) : value(value) {
        if(!value) {
            return;
        }

        updateValue(value);
    }

    FeatureValueEvaluator(const FeatureValueEvaluator& evaluator) : FeatureValueEvaluator(evaluator.getValue()) {};

    std::shared_ptr<Value> getValue() const {
        return value;
    }

    void updateValue(std::shared_ptr<Value> newValue) {
        value = newValue;

        usedKeysCollection = newValue ? std::move(newValue->getUsedKeys()) : std::move(UsedKeysCollection());

        if (value && usedKeysCollection.empty()) {
            // Replacing a static expression also replaces its once_flag.
            staticCache.emplace();
        } else {
            staticCache.reset();
        }
        isZoomDependent = usedKeysCollection.usedKeys.contains(ValueKeys::ZOOM);
        isStateDependant = usedKeysCollection.isStateDependant();
        needsReevaluation = isZoomDependent || isStateDependant;

        if(isZoomDependent) {
            getZoomRange();
        }

        usesFullZoomRange = zoomRange.isFull();
    }

    void getZoomRange() {
        zoomRange = ZoomRange();

        if(value) {
            value->evaluateZoomRange(zoomRange);
        }
    }

    FeatureValueEvaluationResult<ResultType> getResult(const EvaluationContext &context, const ResultType &defaultValue) {
        if (!value) {
            return FeatureValueEvaluationResult<ResultType>::constant(defaultValue);
        }

        if constexpr (std::is_floating_point_v<ResultType> || std::is_same_v<ResultType, Color> ||
                      std::is_same_v<ResultType, Vec2F> || std::is_same_v<ResultType, std::vector<float>>) {
            if (stateTransition && !usedKeysCollection.featureStateKeys.empty()) {
                return stateTransition->evaluate(*value, context, defaultValue);
            }
        }

        if (staticCache) {
            // Tile workers share the style and can reach its first evaluation together.
            std::call_once(staticCache->once, [&] {
                staticCache->result = value->evaluateOr(context, defaultValue);
            });
            return FeatureValueEvaluationResult<ResultType>::constant(*staticCache->result);
        }

        if(!needsReevaluation) {
            return FeatureValueEvaluationResult<ResultType>::constant(value->evaluateOr(context, defaultValue));
        }

        bool stateDependent = isStateDependant && context.featureStateManager;

        if(usesFullZoomRange) {
            return value->evaluateOr(context, defaultValue);
        }

        if(stateDependent && isZoomDependent) {
            auto currentStateId = context.featureStateManager->getCurrentState();
            return FeatureValueEvaluationResult<ResultType>::zoomAndState(value->evaluateOr(context, defaultValue), currentStateId, zoomRange, context.zoomLevel ? *context.zoomLevel : 0.0);
        } else if(stateDependent) {
            auto currentStateId = context.featureStateManager->getCurrentState();
            return FeatureValueEvaluationResult<ResultType>::stateOnly(value->evaluateOr(context, defaultValue), currentStateId);
        } else if(isZoomDependent) {
            return FeatureValueEvaluationResult<ResultType>::zoomOnly(value->evaluateOr(context, defaultValue), zoomRange, context.zoomLevel ? *context.zoomLevel : 0.0);
        }

        // shouldn't happen, one of the cases above covers this
        return value->evaluateOr(context, defaultValue);
    }

    std::shared_ptr<FeatureStateTransition> stateTransition;

private:
    struct StaticCache {
        std::once_flag once;
        std::optional<ResultType> result;
    };

    std::shared_ptr<Value> value;
    UsedKeysCollection usedKeysCollection;
    std::optional<StaticCache> staticCache;

    bool isZoomDependent = false;
    bool usesFullZoomRange = true;
    bool isStateDependant = false;
    bool needsReevaluation = true;

    ZoomRange zoomRange;
};
