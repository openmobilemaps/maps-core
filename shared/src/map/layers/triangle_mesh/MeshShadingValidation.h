#pragma once

#include "MeshShadingParameters.h"
#include <cmath>

namespace MeshShadingValidation {
inline bool isValid(const MeshShadingParameters &parameters) {
    const auto strength = [](double value) { return std::isfinite(value) && value >= 0.0 && value <= 1.0; };
    const auto shininess = [](double value) { return std::isfinite(value) && value >= 1.0 && value <= 1024.0; };
    return strength(parameters.ambientStrength) && strength(parameters.specularStrength) && shininess(parameters.shininess);
}
} // namespace MeshShadingValidation
