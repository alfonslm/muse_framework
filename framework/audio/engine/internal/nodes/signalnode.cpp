/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2026 MuseScore Limited and others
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

#include "signalnode.h"

using namespace muse::audio;
using namespace muse::audio::engine;

static constexpr volume_dbfs_t MINIMUM_OPERABLE_DBFS_LEVEL = volume_dbfs_t::make(-100.f);
static constexpr volume_dbfs_t PRESSURE_MINIMAL_VALUABLE_DIFF = volume_dbfs_t::make(2.5f);

bool SignalNode::isSilent() const
{
    return m_isSilent;
}

AudioSignalChanges SignalNode::audioSignalChanges() const
{
    return m_audioSignalChanges;
}

void SignalNode::onOutputSpecChanged(const OutputSpec& spec)
{
    m_channelPeaks.resize(spec.audioChannelCount, 0.f);

    //! FontDaw: a channel starts silent, so the first level is reported as a rise
    //! (the map's default pressure, 0 dBFS, would swallow a first level just below it)
    for (audioch_t ch = 0; ch < spec.audioChannelCount; ++ch) {
        m_signalValuesMap.try_emplace(ch, AudioSignalVal { MINIMUM_OPERABLE_DBFS_LEVEL });
    }
}

void SignalNode::doSelfProcess(float* buffer, samples_t samplesPerChannel)
{
    const audioch_t channelsCount = m_outputSpec.audioChannelCount;

    for (audioch_t ch = 0; ch < channelsCount; ++ch) {
        m_channelPeaks[ch] = 0.f;
    }

    for (size_t s = 0; s < samplesPerChannel; ++s) {
        const size_t frameOffset = s * channelsCount;
        for (size_t ch = 0; ch < channelsCount; ++ch) {
            const size_t idx = frameOffset + ch;
            const float a = std::fabs(buffer[idx]);
            if (a > m_channelPeaks[ch]) {
                m_channelPeaks[ch] = a;
            }
        }
    }

    m_isSilent = true;
    for (audioch_t ch = 0; ch < channelsCount; ++ch) {
        float peak = m_channelPeaks[ch];
        if (peak > 0.f) {
            m_isSilent = false;
        }
        updateSignalValue(ch, peak);
    }

    notifyAboutChanges();
}

void SignalNode::updateSignalValue(const audioch_t ch, const float newPeak)
{
    volume_dbfs_t newPressure = (newPeak > 0.f) ? volume_dbfs_t(muse::linear_to_db(newPeak)) : MINIMUM_OPERABLE_DBFS_LEVEL;
    newPressure = std::max(newPressure, MINIMUM_OPERABLE_DBFS_LEVEL);

    AudioSignalVal& signalVal = m_signalValuesMap[ch];

    if (muse::is_equal(signalVal.pressure, newPressure)) {
        return;
    }

    //! FontDaw: a rise is reported at once, however small, so a meter never reads low;
    //! only falls smaller than the threshold are skipped, to keep the number of updates down
    const bool isRise = newPressure > signalVal.pressure;
    if (!isRise && std::abs(signalVal.pressure - newPressure) < PRESSURE_MINIMAL_VALUABLE_DIFF) {
        return;
    }

    signalVal.pressure = newPressure;
    m_shouldNotifyAboutChanges = true;
}

// TODO(FontDaw FD-232 PDC) Metering (design, "Metering"): a track's meter measures here, before the
// mixer's compensation delay, so it leads what is heard by that track's delay (the master meter
// is after it). Proposed for RC3: unchanged; a later step stamps meter values like the playhead.
void SignalNode::notifyAboutChanges()
{
    //! NOTE No level meter updates while rendering offline (export): it runs much faster than
    //! real time, so the meters would only flicker, and a parallel export renders tracks on
    //! worker threads, where sending would need to register with the engine's message queue
    //! while the engine thread is blocked waiting for the workers (deadlock)
    if (m_mode == ProcessMode::PlayingOffline) {
        m_shouldNotifyAboutChanges = false;
        return;
    }

    if (m_shouldNotifyAboutChanges) {
        m_audioSignalChanges.send(m_signalValuesMap);
        m_shouldNotifyAboutChanges = false;
    }
}
