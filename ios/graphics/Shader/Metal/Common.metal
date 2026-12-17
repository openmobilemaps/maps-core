/*
 * Copyright (c) 2021 Ubique Innovation AG <https://www.ubique.ch>
 *
 *  This Source Code Form is subject to the terms of the Mozilla Public
 *  License, v. 2.0. If a copy of the MPL was not distributed with this
 *  file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 *  SPDX-License-Identifier: MPL-2.0
 */

#include <metal_stdlib>
using namespace metal;

// Helper functions/constants shared by more than one shader file belong here,
// not copy-pasted per file. Add `#include "Common.metal"` to any .metal file
// that needs them.
//
// This works the same way as DataStructures.metal: in the normal per-file
// Xcode/metallib build each including file gets its own private copy (fine,
// since every .metal file is its own translation unit), and in the
// SwiftPM runtime-compiled fallback (MetalContext.makeRuntimeCompiledLibrary,
// used when there is no precompiled .metallib) this file is concatenated
// exactly once, first, and every other file's `#include "Common.metal"` line
// is stripped so the merged single-translation-unit build doesn't see
// duplicate definitions.

template <typename T>
inline T interpolateBilinearFast(T c00, T c01, T c10, T c11, half2 uv)
{
    half u = uv.x;
    half v = uv.y;
    half w00 = (half)1 - u;
    half w01 = u;
    half w10 = (half)1 - u;
    half w11 = u;
    half oneMinusV = (half)1 - v;
    w00 *= oneMinusV;
    w01 *= oneMinusV;
    w10 *= v;
    w11 *= v;
    return c00 * float(w00) + c01 * float(w01) + c10 * float(w10) + c11 * float(w11);
}

template <typename T>
inline T interpolateBarycentric(T c0, T c1, T c2, float3 bary) {
    // Keep shared terrain edges identical when adjacent triangles reorder their vertices.
    #pragma clang fp reassociate(off) contract(off)
    return c0 * bary[0] + c1 * bary[1] + c2 * bary[2];
}

// Decodes elevation in meters from an RGBA-encoded pixel.
// Matches the provided formula: ((r*256*256*255) + (g*256*255) + (b*255))/10 - 10000
// Same formula as the mapbox branch of Tiled2dMapElevationProvider::getDecodeFactors/
// getDecodeBaseShift (shared/src/map/layers/tiled/vector/Tiled2dMapElevationProvider.cpp) and
// decodeElevation in android/.../ElevationInterpolationShaderOpenGl.cpp -- keep in sync.
inline float decodePackedElevationMeters(half4 rgbaAltitude) {
    return (rgbaAltitude.r * 256.0 * 256.0 * 255.0 +
            rgbaAltitude.g * 256.0 * 255.0 +
            rgbaAltitude.b * 255.0) / 10.0 - 10000.0;
}

inline float decodePackedElevationValue(float3 rgbSample) {
    return rgbSample.r * 256.0 * 256.0 * 255.0 +
           rgbSample.g * 256.0 * 255.0 +
           rgbSample.b * 255.0;
}

// Encodes elevation in meters back into RGB using the inverse of the above scheme.
// We map elevation to a 24-bit integer value V in range [0, 256*256*256-1] where
// elevationMeters = V/10 - 10000  =>  V = (elevationMeters + 10000) * 10
inline half4 encodeElevationMeters(float elevationMeters) {
    float value = (elevationMeters + 10000.0) * 10.0;
    value = clamp(value, 0.0, 16777215.0);

    uint V = (uint)round(value);
    uint r = (V / (256u * 256u)) & 255u;
    uint g = (V / 256u) & 255u;
    uint b = V & 255u;

    return half4((float)r / 255.0, (float)g / 255.0, (float)b / 255.0, 1.0);
}
