/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * FontDaw
 * The notation-first DAW
 *
 * Copyright (C) 2026 FontDaw contributors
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

#pragma once

#include "audio/engine/iplayhead.h"

namespace muse::audio::soundtrack {
//! FontDaw (FD-221): where an export is, for what reads a playhead (fader and pan automation, effects,
//! plug-in instruments). The player stands still during an export, and one position could not serve the workers of the
//! multi-file export, each of which renders at its own place.
//! Written and read by the one thread that renders the chains it was given to.
class ExportPlayhead : public engine::IPlayheadPosition
{
public:
    ExportPlayhead(engine::PlayheadPositionPtr player, sample_rate_t sampleRate)
        : m_player(player), m_position(TimePosition::zero(sampleRate)) {}

    //! Before each block: its first frame, counted from the start of the score. It runs past the end of the
    //! score by the delay compensation's total (FD-232)
    void setFrame(samples_t frame) { m_position = TimePosition::fromSamples(frame, m_position.sampleRate()); }

    const TimePosition& currentPosition() const override { return m_position; }

    //! Tempo, bar and beat are the player's
    MusicalPosition musicalPosition(const TimePosition& position) const override
    {
        return m_player ? m_player->musicalPosition(position) : MusicalPosition();
    }

    //! NOTE No loop: a file is rendered once, from the start to the end. The processed samples and the
    //! presentation time are not known offline, which is what the interface returns by itself

private:
    engine::PlayheadPositionPtr m_player;
    TimePosition m_position;
};

using ExportPlayheadPtr = std::shared_ptr<ExportPlayhead>;
}
