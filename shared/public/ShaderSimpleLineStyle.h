#pragma once

#include <utility>
#include "HalfFloat.h"

struct __attribute__((packed)) ShaderSimpleLineStyle final {
    HalfFloat width;
    HalfFloat colorR;
    HalfFloat colorG;
    HalfFloat colorB;
    HalfFloat colorA;
    HalfFloat opacity;
    HalfFloat lineCap;
#ifndef __APPLE__
    HalfFloat padding; // Keep the OpenGL element size 16-byte aligned (std140).
#endif
};

#ifdef __APPLE__
static_assert(sizeof(ShaderSimpleLineStyle) == 14, "ShaderSimpleLineStyle struct is not packed correctly!");
#else
static_assert(sizeof(ShaderSimpleLineStyle) == 32, "ShaderSimpleLineStyle struct is not packed correctly!");
#endif
