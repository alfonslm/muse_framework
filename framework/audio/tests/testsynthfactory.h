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

#include <algorithm>
#include <memory>
#include <string>

#include "audio/common/audioutils.h"
#include "audio/engine/internal/iaudiofactory.h"
#include "audio/engine/internal/synthesizers/abstractsynthesizer.h"

// FontDaw (FD-351 missing-vsti): a factory that does not find one sound; also used by the app's tests of saving a project
namespace muse::audio::tests {
inline AudioInputParams inputParams(const std::string& id, AudioResourceType type, const std::string& state = {})
{
    AudioInputParams params;
    params.resourceMeta.id = id;
    params.resourceMeta.vendor = "Acme";
    params.resourceMeta.type = resourceTypeName(type);
    if (!state.empty()) {
        params.configuration["componentState"] = state;
    }
    return params;
}

//! Plays a constant, and reports a change of its parameters on request
class TestSynth : public synth::AbstractSynthesizer
{
public:
    using synth::AbstractSynthesizer::AbstractSynthesizer;

    std::string name() const override { return m_params.resourceMeta.id; }
    AudioSourceType type() const override { return m_params.type(); }
    bool isValid() const override { return true; }
    void setOutputSpec(const OutputSpec&) override {}
    const mpe::PlaybackData& playbackData() const override { return m_data; }
    TimePosition playbackPosition() const override { return m_position; }
    void setPlaybackPosition(const TimePosition& position) override { m_position = position; }
    void flushSound() override {}

    samples_t process(float* buffer, samples_t samplesPerChannel) override
    {
        std::fill(buffer, buffer + samplesPerChannel * 2, 0.5f);
        return samplesPerChannel;
    }

    void reportChange()
    {
        m_params.configuration["changed"] = "yes";
        m_paramsChanges.send(m_params);
    }

protected:
    void setupSound(const mpe::PlaybackSetupData&) override {}
    void setupEvents(const mpe::PlaybackData& data) override { m_data = data; }

private:
    mpe::PlaybackData m_data;
    TimePosition m_position;
};

//! Finds every sound but the missing ones
class TestFactory : public engine::IAudioFactory
{
public:
    AudioResourceMetaList availableInputResources() const override { return {}; }
    SoundPresetList availableSoundPresets(const AudioResourceMeta&) const override { return {}; }
    AudioResourceMetaList availableOutputResources() const override { return {}; }

    RetVal<synth::ISynthesizerPtr> makeSynth(const TrackId, const AudioInputParams& params, const PlaybackSetupData&) const override
    {
        if (params.resourceMeta.id == "Missing") {
            return RetVal<synth::ISynthesizerPtr>::make_ret(Ret::Code::UnknownError);
        }
        return make(params);
    }

    RetVal<synth::ISynthesizerPtr> makeDefaultSynth(const TrackId) const override
    {
        if (!hasDefaultSynth) {
            return RetVal<synth::ISynthesizerPtr>::make_ret(Ret::Code::UnknownError);
        }
        return make(inputParams("Default", AudioResourceType::FluidSoundfont));
    }

    void clearSynthSources() override {}
    RetVal<engine::AudioSourceNodePtr> makeEventSource(const TrackId, const mpe::PlaybackData&, const AudioInputParams&,
                                               const std::function<void()>) const override { return {}; }
    engine::FxChainPtr makeMasterFxChain(const AudioFxChain&) const override { return nullptr; }
    engine::FxChainPtr makeTrackFxChain(const TrackId, const AudioFxChain&) const override { return nullptr; }
    engine::FxChainPtr makeFxChainCopy(const TrackId, const AudioFxChain&) const override { return nullptr; }
    void releaseFxChainCopy(const TrackId, const AudioFxChain&) const override {}
    void clearAllFx() override {}

    mutable std::shared_ptr<TestSynth> last;
    bool hasDefaultSynth = true;

private:
    RetVal<synth::ISynthesizerPtr> make(const AudioInputParams& params) const
    {
        last = std::make_shared<TestSynth>(params);
        return RetVal<synth::ISynthesizerPtr>::make_ok(last);
    }
};
}
