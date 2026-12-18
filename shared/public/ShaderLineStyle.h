#pragma once

#include <utility>
#include <cstddef>
#include "HalfFloat.h"

// Field order must match LineStyling in Metal and LineStyle in OpenGL.
struct __attribute__((packed)) ShaderLineStyle final {
    HalfFloat renderedWidth; // Total outer width: width, or gap width + 2 * width for casing lines.
    HalfFloat colorR; // Red component of the painted line color.
    HalfFloat colorG; // Green component of the painted line color.
    HalfFloat colorB; // Blue component of the painted line color.
    HalfFloat colorA; // Alpha component of the painted line color.
    HalfFloat gapColorR; // Red component used between dash segments.
    HalfFloat gapColorG; // Green component used between dash segments.
    HalfFloat gapColorB; // Blue component used between dash segments.
    HalfFloat gapColorA; // Alpha component used between dash segments.
    HalfFloat dashWidth; // Stroke width at integer zoom, used for dash/dot spacing independently of visible width.
    HalfFloat opacity; // Opacity multiplier applied to both line and dash-gap colors.
    HalfFloat blur; // Style blur radius.
    HalfFloat width; // Width of the stroke, or of each casing beside a line gap.
    HalfFloat numDashValue; // Number of source values in the dash pattern.
    HalfFloat dashValue0; // Cumulative end of the first painted dash segment.
    HalfFloat dashValue1; // Cumulative end of the first gap segment.
    HalfFloat dashValue2; // Cumulative end of the second painted dash segment.
    HalfFloat dashValue3; // Cumulative end of the second gap and the complete dash cycle.
    HalfFloat dashFade; // Fraction of a dash gap used to blend between line and gap colors.
    HalfFloat dashAnimationSpeed; // Speed at which the dash pattern moves along the line.
    HalfFloat offset; // Signed lateral line offset in pixels.
    HalfFloat dotted; // 1 for dotted rendering, 0 for regular or dashed rendering.
    HalfFloat dottedSkew; // Dotted-cycle skew controlling dot spacing.
    float progressStart = 0.0f; // Original normalized progress at the fragment start.
    float progressScale = 0.0f; // Converts raw lengthPrefix to normalized progress.
    HalfFloat vertical = 0; // Local-up ribbon; terrain samples only the centerline.
    HalfFloat anchor = 0; // Anchor across the outer width, in half-width units.
    HalfFloat verticalFade = 0; // Strength of the bottom-to-top alpha fade, 0..1.
};

#ifdef __APPLE__
static_assert(offsetof(ShaderLineStyle, vertical) == 54, "Metal line culling reads the vertical flag at byte 54");
static_assert(sizeof(ShaderLineStyle) == 60, "ShaderLineStyle struct is not packed correctly!");
#else
static_assert(offsetof(ShaderLineStyle, vertical) == 25 * sizeof(float), "OpenGL line culling reads the vertical flag at float 25");
static_assert(sizeof(ShaderLineStyle) == 112 && sizeof(ShaderLineStyle) % 16 == 0, "ShaderLineStyle struct is not packed correctly!");
#endif
