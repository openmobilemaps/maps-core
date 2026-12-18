#pragma once

#include "Value.h"
#include <type_traits>

// A weighted snapshot preserves the currently displayed values when a transition is interrupted.
struct FeatureStateTransition {
    struct Endpoint {
        std::shared_ptr<Tiled2dMapVectorStateManager> state;
        double weight;
    };
    std::vector<Endpoint> endpoints;

    template<class T> static T blend(const T &a, const T &b, double progress) {
        if constexpr (std::is_floating_point_v<T>) {
            return a + (b - a) * progress;
        } else if constexpr (std::is_same_v<T, Color>) {
            return Color(blend(a.r, b.r, progress), blend(a.g, b.g, progress),
                         blend(a.b, b.b, progress), blend(a.a, b.a, progress));
        } else if constexpr (std::is_same_v<T, Vec2F>) {
            return Vec2F(blend(a.x, b.x, progress), blend(a.y, b.y, progress));
        } else if constexpr (std::is_same_v<T, std::vector<float>>) {
            if (a.size() != b.size()) return b;
            auto result = a;
            for (size_t i = 0; i < result.size(); ++i) result[i] = blend(a[i], b[i], progress);
            return result;
        } else {
            return b;
        }
    }

    template<class T> T evaluate(const Value &value, const EvaluationContext &context, const T &fallback) const {
        T result = fallback;
        double total = 0;
        for (const auto &endpoint : endpoints) {
            if (endpoint.weight <= 0) continue;
            const EvaluationContext evaluation(context, endpoint.state.get());
            const T next = value.evaluateOr(evaluation, fallback);
            total += endpoint.weight;
            result = total == endpoint.weight ? next : blend(result, next, endpoint.weight / total);
        }
        return result;
    }
};
