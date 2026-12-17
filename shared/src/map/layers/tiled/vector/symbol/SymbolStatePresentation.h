#pragma once

// Screen-space geometry and independent weights for sprite/text crossfades.
struct SymbolStatePresentation {
    bool hasIconGeometry = false;
    double width = 0;
    double height = 0;
    double offsetX = 0;
    double offsetY = 0;
    float iconAlpha = 1;
    float textAlpha = 1;
};
