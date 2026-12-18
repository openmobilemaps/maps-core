#pragma once

inline constexpr char packedDepthOpenGl[] = R"(
    const highp float maxPackedDepthCode = 16777215.0;

    highp float packedDepthCodeFromClipW(highp float clipW) {
        const highp float earthRadiusMeters = 6378137.0;
        highp float depth = clamp(log2(clipW * earthRadiusMeters + 1.0) / 32.0, 0.0, 1.0);
        return min(floor(depth * maxPackedDepthCode + 0.5), maxPackedDepthCode);
    }

    highp vec3 packDepthCode(highp float value) {
        highp float r = floor(value / 65536.0);
        highp float g = floor((value - r * 65536.0) / 256.0);
        highp float b = value - r * 65536.0 - g * 256.0;
        return vec3(r, g, b) / 255.0;
    }

    highp float unpackDepthCode(highp vec3 value) {
        highp vec3 rgb = floor(value * 255.0 + 0.5);
        return dot(rgb, vec3(65536.0, 256.0, 1.0));
    }
)";
