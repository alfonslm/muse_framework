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


//! FontDaw (FD-353 export-tail): an export must not start with what was still sounding from playback, and
//! playback not with what was still sounding from an export.
//!
//! A real FluidSynth plays one held note with a small SoundFont made here, whose release lasts seconds.
//! The render of a synth that was in use before is compared with that of a new one, sample by sample: a
//! voice that is left over, or a program, volume, expression or tuning that is not restored, shows as a
//! difference. Not covered: other controllers, pitch bend and pedals, which no test here sends.

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "global/async/channel.h"
#include "global/modularity/ioc.h"

#include "audio/common/audiosanitizer.h"
#include "audio/engine/iaudioengineconfiguration.h"
#include "engine/internal/synthesizers/fluidsynth/fluidsynth.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::engine;
using namespace muse::audio::synth;

namespace {
constexpr sample_rate_t RATE = 44100;
constexpr samples_t LIVE_BLOCK = 1024;
constexpr samples_t EXPORT_BLOCK = 4096;

constexpr mpe::timestamp_t NOTE_START = 500000; // us
constexpr mpe::duration_t NOTE_DURATION = 1000000;
constexpr samples_t FRAMES_BEFORE_NOTE = RATE / 2 - LIVE_BLOCK;

const midi::Program PROGRAM(0, 5);

class FakeEngineConfiguration : public IAudioEngineConfiguration
{
public:
    void setConfig(const AudioEngineConfig&) override {}
    bool autoProcessOnlineSoundsInBackground() const override { return false; }
    async::Channel<bool> autoProcessOnlineSoundsInBackgroundChanged() const override { return {}; }
    bool isLazyProcessingOfOnlineSoundsEnabled() const override { return false; }
    void setIsLazyProcessingOfOnlineSoundsEnabled(bool) override {}
    async::Channel<bool> isLazyProcessingOfOnlineSoundsEnabledChanged() const override { return {}; }
    bool useSoundFontLowPassFilter() const override { return false; }
    async::Channel<bool> useSoundFontLowPassFilterChanged() const override { return {}; }
    AudioInputParams defaultAudioInputParams() const override { return {}; }
};

// ---------------------------------------------------------------------------------------------
// The SoundFont: a looped triangle wave; program 0 is quieter than program 5, both release slowly
// ---------------------------------------------------------------------------------------------

class Bytes
{
public:
    void u8(int v) { m_data.push_back(static_cast<char>(v)); }
    void u16(int v) { u8(v & 0xff); u8((v >> 8) & 0xff); }
    void u32(uint32_t v) { u16(static_cast<int>(v & 0xffff)); u16(static_cast<int>(v >> 16)); }

    void name(const std::string& s)
    {
        for (size_t i = 0; i < 20; ++i) {
            u8(i < s.size() ? s[i] : 0);
        }
    }

    void raw(const std::string& s) { m_data += s; }

    void chunk(const std::string& id, const Bytes& content)
    {
        raw(id);
        u32(static_cast<uint32_t>(content.m_data.size()));
        raw(content.m_data);
        if (content.m_data.size() % 2) {
            u8(0);
        }
    }

    const std::string& data() const { return m_data; }

private:
    std::string m_data;
};

std::string makeSoundFont()
{
    constexpr int GEN_INSTRUMENT = 41;
    constexpr int GEN_SAMPLE_MODES = 54;
    constexpr int GEN_SAMPLE_ID = 53;
    constexpr int GEN_RELEASE = 38;
    constexpr int GEN_ATTENUATION = 48;
    constexpr int RELEASE_TIMECENTS = 2400; // 4 s
    constexpr int PERIOD = 100;
    constexpr int SAMPLES = PERIOD * 10;

    Bytes info, sdta, pdta;

    Bytes version, engine, title;
    version.u16(2);
    version.u16(1);
    engine.raw(std::string("EMU8000\0", 8));
    title.raw(std::string("Test\0\0", 6));
    info.raw("INFO");
    info.chunk("ifil", version);
    info.chunk("isng", engine);
    info.chunk("INAM", title);

    Bytes smpl;
    for (int i = 0; i < SAMPLES; ++i) {
        const int phase = i % PERIOD;
        smpl.u16((phase < PERIOD / 2 ? phase : PERIOD - phase) * 800 - 20000);
    }
    for (int i = 0; i < 46; ++i) {
        smpl.u16(0);
    }
    sdta.raw("sdta");
    sdta.chunk("smpl", smpl);

    Bytes phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr;
    auto preset = [&phdr](const std::string& name, int program, int bag) {
        phdr.name(name);
        phdr.u16(program);
        phdr.u16(0);
        phdr.u16(bag);
        phdr.u32(0);
        phdr.u32(0);
        phdr.u32(0);
    };
    auto bag = [](Bytes& b, int gen) {
        b.u16(gen);
        b.u16(0);
    };
    auto gen = [](Bytes& b, int id, int value) {
        b.u16(id);
        b.u16(value);
    };

    preset("Quiet", 0, 0);
    preset("Loud", PROGRAM.program, 1);
    preset("EOP", 0, 2);
    bag(pbag, 0);
    gen(pgen, GEN_ATTENUATION, 200);
    gen(pgen, GEN_INSTRUMENT, 0);
    bag(pbag, 2);
    gen(pgen, GEN_INSTRUMENT, 0);
    bag(pbag, 3);
    gen(pgen, 0, 0);

    inst.name("Triangle");
    inst.u16(0);
    inst.name("EOI");
    inst.u16(1);
    bag(ibag, 0);
    gen(igen, GEN_RELEASE, RELEASE_TIMECENTS);
    gen(igen, GEN_SAMPLE_MODES, 1);
    gen(igen, GEN_SAMPLE_ID, 0);
    bag(ibag, 3);
    gen(igen, 0, 0);

    for (int i = 0; i < 10; ++i) {
        pmod.u8(0);
        imod.u8(0);
    }

    shdr.name("Triangle");
    shdr.u32(0);
    shdr.u32(SAMPLES);
    shdr.u32(PERIOD);
    shdr.u32(SAMPLES - PERIOD);
    shdr.u32(RATE);
    shdr.u8(69);
    shdr.u8(0);
    shdr.u16(0);
    shdr.u16(1);
    shdr.name("EOS");
    for (int i = 0; i < 26; ++i) {
        shdr.u8(0);
    }

    pdta.raw("pdta");
    pdta.chunk("phdr", phdr);
    pdta.chunk("pbag", pbag);
    pdta.chunk("pmod", pmod);
    pdta.chunk("pgen", pgen);
    pdta.chunk("inst", inst);
    pdta.chunk("ibag", ibag);
    pdta.chunk("imod", imod);
    pdta.chunk("igen", igen);
    pdta.chunk("shdr", shdr);

    Bytes riff, file;
    riff.raw("sfbk");
    riff.chunk("LIST", info);
    riff.chunk("LIST", sdta);
    riff.chunk("LIST", pdta);
    file.chunk("RIFF", riff);
    return file.data();
}

OutputSpec spec(samples_t block, sample_rate_t rate = RATE)
{
    OutputSpec s;
    s.sampleRate = rate;
    s.samplesPerChannel = block;
    s.audioChannelCount = 2;
    return s;
}

float peak(const std::vector<float>& buffer, samples_t frames)
{
    float result = 0.f;
    for (size_t i = 0; i < static_cast<size_t>(frames) * 2; ++i) {
        result = std::max(result, std::abs(buffer.at(i)));
    }
    return result;
}

//! The first frame that differs, -1 if there is none
int firstDifference(const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.size() != b.size()) {
        return 0;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            return static_cast<int>(i / 2);
        }
    }
    return -1;
}
}

class Audio_FluidSynthTailTests : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        s_soundFont = (std::filesystem::temp_directory_path() / ("fontdaw_fluidsynthtail_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
                                                                 + ".sf2")).string();
        const std::string data = makeSoundFont();
        std::ofstream(s_soundFont, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
    }

    static void TearDownTestSuite()
    {
        //! NOTE The SoundFont cache keeps the file open until the program ends, so this can fail (Windows)
        std::error_code ec;
        std::filesystem::remove(s_soundFont, ec);
    }

    void SetUp() override
    {
        AudioSanitizer::setupEngineThread();
        AudioSanitizer::setOperationType(OperationType::LongOperation); // the calls are the ones of an export's operation
        modularity::globalIoc()->registerExport<IAudioEngineConfiguration>("utests", std::make_shared<FakeEngineConfiguration>());
    }

    void TearDown() override
    {
        modularity::globalIoc()->unregister<IAudioEngineConfiguration>("utests");
        AudioSanitizer::setOperationType(OperationType::Undefined);
    }

    //! As the engine makes one: the driver's spec, idle
    std::unique_ptr<FluidSynth> makeSynth(sample_rate_t liveRate = RATE) const
    {
        auto synth = std::make_unique<FluidSynth>(AudioSourceParams());
        EXPECT_TRUE(synth->init(spec(LIVE_BLOCK, liveRate)));
        EXPECT_TRUE(synth->addSoundFonts({ io::path_t(s_soundFont) }));
        synth->setPreset(PROGRAM);

        mpe::ArrangementContext arrangement;
        arrangement.nominalTimestamp = arrangement.actualTimestamp = NOTE_START;
        arrangement.nominalDuration = arrangement.actualDuration = NOTE_DURATION;
        mpe::PitchContext pitch;
        pitch.nominalPitchLevel = 20; // a little off the key, so that the note is tuned
        mpe::ExpressionContext expression;
        expression.velocityOverride = 1.f;

        mpe::PlaybackData data;
        data.setupData = mpe::PlaybackSetupData(mpe::SoundId::Piano, mpe::SoundCategory::Keyboards);
        data.originEvents[NOTE_START].emplace_back(mpe::NoteEvent(std::move(arrangement), std::move(pitch), std::move(expression)));
        synth->setup(data);
        return synth;
    }

    static std::vector<float> render(FluidSynth& synth, samples_t frames, samples_t block)
    {
        std::vector<float> result(static_cast<size_t>(frames) * 2, 0.f);
        for (samples_t done = 0; done < frames;) {
            const samples_t count = std::min(block, frames - done);
            synth.process(result.data() + static_cast<size_t>(done) * 2, count);
            done += count;
        }
        return result;
    }

    //! The order of the calls is the one of AudioContext::doSaveSoundTrack
    static void setMode(FluidSynth& synth, ProcessMode mode)
    {
        synth.setMode(mode);
        synth.flushSound();
    }

    static void seekToStart(FluidSynth& synth)
    {
        synth.setPlaybackPosition(TimePosition::fromSamples(0, RATE));
        synth.flushSound();
    }

    static std::vector<float> exportAll(FluidSynth& synth, samples_t frames = RATE * 2, sample_rate_t liveRate = RATE)
    {
        seekToStart(synth);
        setMode(synth, ProcessMode::PlayingOffline);
        synth.setOutputSpec(spec(EXPORT_BLOCK));
        std::vector<float> result = render(synth, frames, EXPORT_BLOCK);
        synth.setOutputSpec(spec(LIVE_BLOCK, liveRate));
        setMode(synth, ProcessMode::Idle);
        seekToStart(synth);
        return result;
    }

    //! Stops in the middle of the note. The block is no multiple of FluidSynth's own (64 frames)
    static std::vector<float> playIntoNote(FluidSynth& synth, samples_t block = 1000)
    {
        setMode(synth, ProcessMode::Playing);
        std::vector<float> result = render(synth, RATE, block);
        setMode(synth, ProcessMode::Idle);
        return result;
    }

    static inline std::string s_soundFont;
};

TEST_F(Audio_FluidSynthTailTests, NewSynth_IsSilentUntilTheNoteAndThenSounds)
{
    const std::vector<float> fresh = exportAll(*makeSynth());

    EXPECT_EQ(peak(fresh, FRAMES_BEFORE_NOTE), 0.f);
    EXPECT_GT(peak(fresh, RATE), 0.05f);
}

TEST_F(Audio_FluidSynthTailTests, ExportAfterStopInANote_IsLikeThatOfANewSynth)
{
    const std::vector<float> fresh = exportAll(*makeSynth());

    auto used = makeSynth();
    const std::vector<float> live = playIntoNote(*used);
    ASSERT_GT(peak(live, RATE), 0.05f);

    // the driver goes on after the stop: the note is in its release when the export starts
    ASSERT_GT(peak(render(*used, LIVE_BLOCK * 4, LIVE_BLOCK), LIVE_BLOCK * 4), 0.05f);

    const std::vector<float> exported = exportAll(*used);
    EXPECT_EQ(peak(exported, EXPORT_BLOCK), 0.f);
    EXPECT_EQ(peak(exported, FRAMES_BEFORE_NOTE), 0.f);
    EXPECT_EQ(firstDifference(exported, fresh), -1);
}

//! The export stops the playback itself: nothing is rendered between the stop and the offline mode
TEST_F(Audio_FluidSynthTailTests, ExportWhilePlaying_IsLikeThatOfANewSynth)
{
    const std::vector<float> fresh = exportAll(*makeSynth());

    auto used = makeSynth();
    ASSERT_GT(peak(playIntoNote(*used), RATE), 0.05f);

    const std::vector<float> exported = exportAll(*used);
    EXPECT_EQ(peak(exported, FRAMES_BEFORE_NOTE), 0.f);
    EXPECT_EQ(firstDifference(exported, fresh), -1);

    // also if the mode changes from playing to offline directly
    setMode(*used, ProcessMode::Playing);
    ASSERT_GT(peak(render(*used, RATE, LIVE_BLOCK), RATE), 0.05f);
    EXPECT_EQ(firstDifference(exportAll(*used), fresh), -1);
}

TEST_F(Audio_FluidSynthTailTests, SecondExport_IsLikeTheFirst)
{
    auto synth = makeSynth();
    const std::vector<float> first = exportAll(*synth);
    EXPECT_EQ(firstDifference(exportAll(*synth), first), -1);

    // the first one was aborted in the note, and not on a block of FluidSynth
    exportAll(*synth, RATE - 7);
    EXPECT_EQ(firstDifference(exportAll(*synth), first), -1);
}

TEST_F(Audio_FluidSynthTailTests, PlaybackAfterExport_IsLikeThatOfANewSynth)
{
    const std::vector<float> fresh = playIntoNote(*makeSynth(), LIVE_BLOCK);

    auto used = makeSynth();
    exportAll(*used, RATE - 7);

    const std::vector<float> live = playIntoNote(*used, LIVE_BLOCK);
    EXPECT_EQ(peak(live, FRAMES_BEFORE_NOTE), 0.f);
    EXPECT_EQ(firstDifference(live, fresh), -1);
}

//! The driver runs at another sample rate than the export: setOutputSpec() makes a new synth then, too
TEST_F(Audio_FluidSynthTailTests, OtherSampleRateForPlayback_IsLikeANewSynth)
{
    constexpr sample_rate_t LIVE_RATE = 48000;
    const std::vector<float> freshExport = exportAll(*makeSynth(LIVE_RATE), RATE * 2, LIVE_RATE);
    const std::vector<float> freshLive = playIntoNote(*makeSynth(LIVE_RATE));
    EXPECT_EQ(firstDifference(freshExport, exportAll(*makeSynth())), -1);

    auto used = makeSynth(LIVE_RATE);
    EXPECT_EQ(firstDifference(playIntoNote(*used), freshLive), -1);
    EXPECT_EQ(firstDifference(exportAll(*used, RATE * 2, LIVE_RATE), freshExport), -1);

    exportAll(*used, RATE - 7, LIVE_RATE); // aborted in the note
    EXPECT_EQ(firstDifference(playIntoNote(*used), freshLive), -1);
}
