/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2021 MuseScore Limited and others
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef MUSE_AUDIO_AUDIOMATHUTILS_H
#define MUSE_AUDIO_AUDIOMATHUTILS_H

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

#include "audio/common/audiotypes.h"

namespace muse::audio::dsp {
inline float balanceGain(const balance_t balance, const int audioChannelNumber)
{
    return (audioChannelNumber * 2 - 1) * balance + 1.f;
}

inline float samplesRootMeanSquare(const float squaredSum, const samples_t sampleCount)
{
    return std::sqrt(squaredSum / sampleCount);
}

inline float sampleAttackTimeCoefficient(const unsigned int sampleRate, const float attackTimeInSecs)
{
    return std::exp(-std::log(9) / (sampleRate * attackTimeInSecs));
}

inline float sampleReleaseTimeCoefficient(const unsigned int sampleRate, const float releaseTimeInSecs)
{
    return std::exp(-std::log(9) / (sampleRate * releaseTimeInSecs));
}

inline void multiplySamples(float* buffer, const audioch_t& audioChannelsCount,
                            const audioch_t& audioChannelNumber, const samples_t& samplesPerChannel,
                            const float& multiplier)
{
    for (samples_t i = 0; i < samplesPerChannel; ++i) {
        int idx = i * audioChannelsCount + audioChannelNumber;

        buffer[idx] *= multiplier;
    }
}

//! FontDaw: raises peak to the highest absolute sample in buffer; a non-finite sample sets it to +infinity
inline void updatePeak(float& peak, const float* buffer, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const float s = buffer[i];
        if (!std::isfinite(s)) {
            peak = std::numeric_limits<float>::infinity();
            return;
        }
        const float a = std::fabs(s);
        if (a > peak) {
            peak = a;
        }
    }
}

template<typename T>
constexpr T convertFloatSamples(const float value, const int bits)
{
    const int64_t max_val = (1LL << (bits - 1)) - 1LL;
    if (bits > 24) {
        //! FontDaw: a float cannot hold 2^31 - 1, so full scale would round to 2^31 and overflow int32
        const double clamped = std::clamp(static_cast<double>(value), -1.0, 1.0);
        return static_cast<T>(std::llround(clamped * static_cast<double>(max_val)));
    }
    const float clampedValue = std::clamp(value, -1.0f, 1.0f);
    const float scaledValue = clampedValue * max_val;
    return static_cast<T>(std::round(scaledValue));
}
}

#endif // MUSE_AUDIO_AUDIOMATHUTILS_H
