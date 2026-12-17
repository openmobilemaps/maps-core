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
#include <array>
#include <cmath>

namespace lut {
    namespace {
        constexpr int coreTableSize = 1024;

        constexpr double pi        = M_PI;
        constexpr double twoPi     = 2.0 * pi;
        constexpr double invPi     = 1.0 / pi;
        constexpr double invTwoPi  = 1.0 / twoPi;
        constexpr double scale     = coreTableSize * invPi;
        constexpr int paddedSize   = coreTableSize + 6;

        // Precomputed sin/cos tables with 3-point padding
        std::array<double, paddedSize> generateTable(bool isSin) {
            std::array<double, paddedSize> table{};
            for (int i = 0; i < coreTableSize; ++i) {
                double angle = (pi * i) / coreTableSize;
                table[i + 3] = isSin ? std::sin(angle) : std::cos(angle);
            }
            for (int i = -3; i < 0; ++i) {
                double angle = (pi * i) / coreTableSize;
                table[3 + i] = isSin ? std::sin(angle) : std::cos(angle);
            }
            for (int i = 0; i < 3; ++i) {
                double angle = pi + (pi * i) / coreTableSize;
                table[coreTableSize + 3 + i] = isSin ? std::sin(angle) : std::cos(angle);
            }
            return table;
        }

        const auto sinTable = generateTable(true);
        const auto cosTable = generateTable(false);

        inline double catmullRom(double y0, double y1, double y2, double y3, double t) {
            double a0 = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
            double a1 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
            double a2 = -0.5 * y0 + 0.5 * y2;
            double a3 = y1;
            return ((a0 * t + a1) * t + a2) * t + a3;
        }

        struct LookupInfo {
            int startIndex;
            double t;
            bool negate;
        };

        inline LookupInfo reduce(double x) {
            x -= std::floor(x * invTwoPi) * twoPi;

            bool negate = false;
            if (x >= pi) {
                x = twoPi - x;
                negate = true;
            }

            double indexF = x * scale;
            int i1 = static_cast<int>(indexF);
            double t = indexF - i1;

            return { i1 + 3, t, negate };
        }

        inline double interpolate(const std::array<double, paddedSize>& table, const LookupInfo& info, bool isSin = true) {
            const double* base = &table[info.startIndex - 1];
            double value = catmullRom(base[0], base[1], base[2], base[3], info.t);

            // For cosine, don't flip sign on symmetry reduction
            return isSin && info.negate ? -value : value;
        }
    }

    inline double sin(double x) {
        return interpolate(sinTable, reduce(x));
    }

    inline double cos(double x) {
        return interpolate(cosTable, reduce(x), false);
    }

    inline void sincos(double x, double& s, double& c) {
        LookupInfo info = reduce(x);
        s = interpolate(sinTable, info);
        c = interpolate(cosTable, info, false);
    }

    // atan(exp(t)) for Web Mercator inverse latitude.
    // For EPSG:3857, t = y * π / 20037508.34 ∈ [-π, π] (y in world bounds).
    // Then atan(exp(t)) ∈ [atan(e^{-π}), atan(e^{π})] ≈ [0.04301, 1.52778] ⊂ (0, π/2).
    // lat_deg = atanExp(t) * (360/π) - 90 ∈ [±85.051°].
    // 1024 samples + Catmull-Rom: ~2e-9 rad (~2 cm of latitude). Linear would need ~4000
    // entries for ~1 m, and ~1024 linear is ~15 m.
    namespace {
        constexpr int atanExpTableSize = 1024;
        constexpr double atanExpTMin = -pi;
        constexpr double atanExpTMax = pi;
        constexpr double atanExpTSpan = atanExpTMax - atanExpTMin;
        constexpr double atanExpInvStep = (atanExpTableSize - 1) / atanExpTSpan;
        constexpr int atanExpPaddedSize = atanExpTableSize + 2; // nodes [-1, N]

        std::array<double, atanExpPaddedSize> generateAtanExpTable() {
            std::array<double, atanExpPaddedSize> table{};
            const double step = atanExpTSpan / (atanExpTableSize - 1);
            for (int i = -1; i <= atanExpTableSize; ++i) {
                const double t = atanExpTMin + step * i;
                table[i + 1] = std::atan(std::exp(t));
            }
            return table;
        }

        const auto atanExpTable = generateAtanExpTable();
    }

    inline double atanExp(double t) {
        if (t <= atanExpTMin) {
            return atanExpTable[1];
        }
        if (t >= atanExpTMax) {
            return atanExpTable[atanExpTableSize];
        }
        const double indexF = (t - atanExpTMin) * atanExpInvStep;
        int i = static_cast<int>(indexF);
        if (i >= atanExpTableSize - 1) {
            return atanExpTable[atanExpTableSize];
        }
        const double u = indexF - i;
        // padded so table[i] is node i-1
        return catmullRom(atanExpTable[i], atanExpTable[i + 1], atanExpTable[i + 2], atanExpTable[i + 3], u);
    }
}
