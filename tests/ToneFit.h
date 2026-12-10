// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace ezmtest {

struct ToneFit
{
    double amplitude = 0.0;
    double snrDb = 0.0;
};

inline ToneFit fitTone(const std::vector<float>& captured, double toneHz, double rate)
{
    // THD+N-style measurement: fit the tone per 50 ms window (as a meter's tracking notch
    // does, so a slow sub-sample change of delay does not count), subtract, sum the rest.
    constexpr std::size_t window = 2400;
    double signal = 0, noise = 0, amplitude = 0;
    int windows = 0;
    for (std::size_t start = 0; start + window <= captured.size(); start += window, ++windows) {
        // Least squares for x ~ a*sin + b*cos + c*u*sin + d*u*cos (u: time within the
        // window): the u-terms follow a frequency offset of a few ppm, like a tracking notch.
        double m[4][5] = {};
        auto basis = [&](std::size_t i, double* v) {
            const double ph = 2.0 * std::numbers::pi * toneHz * double(start + i) / rate;
            const double u = (double(i) - window / 2.0) / window;
            v[0] = std::sin(ph); v[1] = std::cos(ph); v[2] = u * v[0]; v[3] = u * v[1];
        };
        for (std::size_t i = 0; i < window; ++i) {
            double v[4];
            basis(i, v);
            for (int r1 = 0; r1 < 4; ++r1) {
                for (int c1 = 0; c1 < 4; ++c1) m[r1][c1] += v[r1] * v[c1];
                m[r1][4] += v[r1] * captured[start + i];
            }
        }
        for (int k = 0; k < 4; ++k) // Gauss-Jordan
            for (int r1 = 0; r1 < 4; ++r1) {
                if (r1 == k) continue;
                const double f = m[r1][k] / m[k][k];
                for (int c1 = k; c1 < 5; ++c1) m[r1][c1] -= f * m[k][c1];
            }
        double coef[4];
        for (int k = 0; k < 4; ++k) coef[k] = m[k][4] / m[k][k];
        amplitude += std::sqrt(coef[0] * coef[0] + coef[1] * coef[1]);
        for (std::size_t i = 0; i < window; ++i) {
            double v[4];
            basis(i, v);
            const double fit = coef[0] * v[0] + coef[1] * v[1] + coef[2] * v[2] + coef[3] * v[3];
            signal += fit * fit;
            noise += (captured[start + i] - fit) * (captured[start + i] - fit);
        }
    }
    return { amplitude / std::max(windows, 1), 10.0 * std::log10(signal / std::max(noise, 1e-30)) };
}

} // namespace ezmtest
