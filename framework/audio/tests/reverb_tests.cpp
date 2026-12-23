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

//! FontDaw (FD-355 reverb-gaps): the reverb allocates and frees nothing in process(), keeps its tail when
//! the block size changes, starts afresh after resetState(), and sounds the same as before the repair

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define REVERB_TESTS_WITH_ASAN
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define REVERB_TESTS_WITH_ASAN
#endif
#endif

#if defined(REVERB_TESTS_WITH_ASAN) && !defined(_MSC_VER)
#define REVERB_TESTS_COUNT_ALLOCATIONS
//! As in <sanitizer/allocator_interface.h>, which GCC's packages don't always bring
extern "C" int __sanitizer_install_malloc_and_free_hooks(void (* mallocHook)(const volatile void*, size_t),
                                                         void (* freeHook)(const volatile void*));
#endif

#include "audio/common/audiotypes.h"

#include "audio/engine/internal/fx/reverb/reverbprocessor.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::fx;

namespace {
//! ReverbProcessor's parameters can't be reached from outside yet. The tests need them for the branches and
//! the qualities that the default settings leave out; an explicit instantiation may name a private member
void setParameter(ReverbProcessor& reverb, int32_t index, float value);

template<void(ReverbProcessor::* Member)(int32_t, float)>
struct ParameterAccess {
    friend void setParameter(ReverbProcessor& reverb, int32_t index, float value) { (reverb.*Member)(index, value); }
};

template struct ParameterAccess<&ReverbProcessor::setParameter>;

//! Positions in ReverbProcessor::Params
constexpr int32_t QUALITY = 0;
constexpr int32_t VELVET_IN = 1;
constexpr int32_t DRY_LEVEL = 3;
constexpr int32_t LATE_LEVEL = 4;
constexpr int32_t MOD_TYPE = 11;
constexpr int32_t LOW_CUT_FREQ = 20;
constexpr int32_t HIGH_CUT_FREQ = 21;
constexpr int32_t PEAK_GAIN = 23;

constexpr float DEFAULT_QUALITY = 4.f;

//! Counts what this thread allocates and frees. The reverb takes its memory with malloc, realloc and new, so
//! a replaced operator new would miss most of it; the hooks of AddressSanitizer see all three.
//! Only a build with AddressSanitizer has them, which the unit-test build is.
thread_local bool s_counting = false;
thread_local size_t s_allocations = 0;
thread_local size_t s_frees = 0;

#ifdef REVERB_TESTS_COUNT_ALLOCATIONS
void onMalloc(const volatile void*, size_t)
{
    if (s_counting) {
        ++s_allocations;
    }
}

void onFree(const volatile void*)
{
    if (s_counting) {
        ++s_frees;
    }
}

bool installAllocationHooks()
{
    static const bool ok = __sanitizer_install_malloc_and_free_hooks(onMalloc, onFree) != 0;
    return ok;
}

#endif

template<typename Func>
void countAllocations(Func func)
{
    s_allocations = 0;
    s_frees = 0;
    s_counting = true;
    func();
    s_counting = false;
}

using ReverbPtr = std::unique_ptr<ReverbProcessor>;

OutputSpec makeSpec(sample_rate_t sampleRate, audioch_t channels, samples_t block = 512)
{
    OutputSpec spec;
    spec.sampleRate = sampleRate;
    spec.samplesPerChannel = block;
    spec.audioChannelCount = channels;
    return spec;
}

ReverbPtr makeReverb(const OutputSpec& spec)
{
    ReverbPtr reverb = std::make_unique<ReverbProcessor>(AudioFxParams());
    reverb->init(spec);
    return reverb;
}

//! The same numbers on every platform (the distributions of <random> are not)
std::vector<float> noise(size_t count, float amplitude, uint32_t seed = 1)
{
    std::vector<float> result(count);
    uint32_t state = seed;
    for (float& v : result) {
        state = state * 1664525u + 1013904223u;
        v = amplitude * (static_cast<float>(state >> 8) / 8388608.f - 1.f);
    }
    return result;
}

//! Interleaved: a burst of noise, then silence, so that what follows is the tail
std::vector<float> noiseBurst(samples_t frames, samples_t burstFrames, audioch_t channels)
{
    std::vector<float> result = noise(burstFrames * channels, 0.5f);
    result.resize(frames * channels, 0.f);
    return result;
}

std::vector<float> impulse(samples_t frames, audioch_t channels)
{
    std::vector<float> result(frames * channels, 0.f);
    std::fill(result.begin(), result.begin() + channels, 1.f);
    return result;
}

//! Processes `signal` in blocks of the given sizes, one after the other and round again
std::vector<float> render(ReverbProcessor& reverb, std::vector<float> signal, audioch_t channels, const std::vector<samples_t>& blocks)
{
    const samples_t frames = signal.size() / channels;
    size_t i = 0;
    for (samples_t done = 0; done < frames; ++i) {
        const samples_t block = std::min<samples_t>(blocks[i % blocks.size()], frames - done);
        reverb.process(signal.data() + done * channels, block);
        done += block;
    }
    return signal;
}

//! Bit for bit, and says where the first difference is
::testing::AssertionResult sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.size() != b.size()) {
        return ::testing::AssertionFailure() << "sizes " << a.size() << " and " << b.size();
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::memcmp(&a[i], &b[i], sizeof(float)) != 0) {
            return ::testing::AssertionFailure() << "sample " << i << " of " << a.size() << ": " << a[i] << " and " << b[i];
        }
    }
    return ::testing::AssertionSuccess();
}

float peak(const std::vector<float>& signal, size_t from)
{
    float result = 0.f;
    for (size_t i = from; i < signal.size(); ++i) {
        result = std::max(result, std::abs(signal[i]));
    }
    return result;
}

//! FNV-1a over the bits of the samples
uint64_t hashOf(const std::vector<float>& signal)
{
    uint64_t hash = 14695981039346656037ull;
    for (float v : signal) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        for (int shift = 0; shift < 32; shift += 8) {
            hash = (hash ^ ((bits >> shift) & 0xffu)) * 1099511628211ull;
        }
    }
    return hash;
}

constexpr size_t PROBES = 8;

struct Reference {
    sample_rate_t sampleRate = 0;
    audioch_t channels = 0;
    bool isImpulse = false;
    float quality = 0.f;
    uint64_t hash = 0;
    std::array<float, PROBES> probes; // samples spread over the render
};

//! About two seconds in whole blocks of 512 frames (a short last block would have cut the old tail), rendered with the code before the repair (framework 2cd385f1,
//! Linux x86-64). To print a table: run the test with REVERB_TESTS_PRINT_REFERENCE set
const std::vector<Reference> REFERENCES = {
    { 44100, 1, true, 4.0f, 0x2751464d4f6d5be6ull,
      { 4.24369751e-03f, -1.60672411e-03f, -2.70257238e-04f, 1.80832445e-04f, 2.25210228e-04f, 5.73090620e-05f, -3.94540875e-05f,
        1.75598670e-05f } },
    { 44100, 1, false, 4.0f, 0x1bebecb6decfbbe3ull,
      { -3.28442901e-01f, -1.62128173e-02f, -1.22840544e-02f, 1.99613888e-02f, 3.97538953e-03f, 6.73851836e-03f, 4.41570417e-04f,
        -2.93974241e-04f } },
    { 44100, 2, true, 4.0f, 0x2ed844499358694eull,
      { 4.24369751e-03f, -1.60672411e-03f, -1.70678410e-04f, 2.26253440e-04f, 2.27208075e-04f, 8.14097875e-05f, -3.26507361e-05f,
        1.84215223e-05f } },
    { 44100, 2, false, 4.0f, 0x66f5e98c3e3398d6ull,
      { 1.16761066e-01f, -4.74670790e-02f, 7.43341458e-04f, -1.10426545e-02f, -3.01560061e-03f, -1.63373174e-04f, 1.75525330e-03f,
        -1.93254731e-04f } },
    { 48000, 1, true, 4.0f, 0x42622aa7656d87e4ull,
      { -2.30440707e-03f, -2.76155141e-03f, -2.97150458e-04f, -2.69206157e-05f, -7.54885332e-06f, 2.96492235e-05f, -3.79133453e-05f,
        4.55060172e-06f } },
    { 48000, 1, false, 4.0f, 0xc4d268c6954146b8ull,
      { -1.55983031e-01f, -6.67444989e-02f, 1.05222929e-02f, -3.22402418e-02f, 2.46926490e-03f, -3.69883189e-03f, 1.21377164e-03f,
        -4.43007419e-04f } },
    { 48000, 2, true, 4.0f, 0x23252154e16c6b1dull,
      { -1.70018509e-04f, -2.37721391e-03f, 1.29832653e-03f, 5.63337053e-05f, -1.89960792e-05f, 2.81541361e-05f, -2.99382973e-05f,
        5.30554189e-06f } },
    { 48000, 2, false, 4.0f, 0x6e4e9fea3e347debull,
      { -1.90250799e-02f, -6.17842637e-02f, 7.00188242e-03f, -6.01363694e-03f, -1.24366675e-03f, 1.11991086e-03f, 1.44977050e-04f,
        -9.61136480e-04f } },
    { 48000, 2, false, 1.0f, 0xcf462e213886162bull,
      { -3.08155790e-02f, -9.68395825e-03f, -7.11173005e-03f, 8.91302433e-03f, -3.26066697e-03f, 2.20898725e-03f, -5.86835376e-04f,
        -7.08279083e-04f } },
    { 48000, 2, false, 2.0f, 0x6b827ddd3f263c80ull,
      { -2.97714435e-02f, 4.29413877e-02f, 3.14470679e-02f, -2.81353598e-03f, 8.23189504e-03f, -3.60985333e-03f, -2.81368732e-04f,
        1.19082004e-04f } },
    { 48000, 2, false, 3.0f, 0x98d238684de0b10aull,
      { -3.02539974e-01f, -3.87445502e-02f, -2.82532331e-02f, 7.75662437e-03f, 2.93527055e-03f, 4.67853621e-03f, -5.09563193e-04f,
        1.10260429e-04f } },
};

std::vector<float> renderReference(const Reference& ref)
{
    const samples_t frames = ref.sampleRate * 2 / 512 * 512;
    ReverbPtr reverb = makeReverb(makeSpec(ref.sampleRate, ref.channels));
    if (ref.quality != DEFAULT_QUALITY) {
        setParameter(*reverb, QUALITY, ref.quality);
    }
    return render(*reverb, ref.isImpulse ? impulse(frames, ref.channels) : noiseBurst(frames, ref.sampleRate / 4, ref.channels),
                  ref.channels, { 512 });
}

//! An odd step, so that both channels are probed
size_t probeIndex(size_t probe, size_t size)
{
    return ((probe + 1) * (size / (PROBES + 1))) | (probe & 1);
}

//! Settings that reach every branch of the processing
void useEveryBranch(ReverbProcessor& reverb)
{
    setParameter(reverb, VELVET_IN, 1.f);
    setParameter(reverb, DRY_LEVEL, 0.f);
    setParameter(reverb, LOW_CUT_FREQ, 100.f);
    setParameter(reverb, HIGH_CUT_FREQ, 8000.f);
    setParameter(reverb, PEAK_GAIN, 6.f);
    setParameter(reverb, MOD_TYPE, 1.f);
}

void expectNoAllocations(ReverbProcessor& reverb, audioch_t channels, const std::vector<samples_t>& blocks)
{
    for (samples_t block : blocks) {
        std::vector<float> buffer = noise(block * channels, 0.5f);
        countAllocations([&]() { reverb.process(buffer.data(), block); });
        EXPECT_EQ(s_allocations, 0u) << "block of " << block << " frames";
        EXPECT_EQ(s_frees, 0u) << "block of " << block << " frames";
    }
}

const std::vector<samples_t> CONSTANT_BLOCKS = { 512, 512, 512 };
const std::vector<samples_t> CHANGING_BLOCKS = { 64, 512, 1000, 37, 8192, 1, 512 };
const std::vector<samples_t> OVERSIZED_BLOCKS = { 512, 20000, 512 };
}

#ifdef REVERB_TESTS_COUNT_ALLOCATIONS
//! The other tests mean something only if the counter sees every kind of allocation
TEST(Audio_ReverbTests, TheCounterSeesMallocReallocAndNew)
{
    ASSERT_TRUE(installAllocationHooks());

    void* volatile p = nullptr;
    countAllocations([&]() { p = std::malloc(16); });
    EXPECT_EQ(s_allocations, 1u);
    EXPECT_EQ(s_frees, 0u);

    countAllocations([&]() { p = std::realloc(p, 4096); });
    EXPECT_EQ(s_allocations, 1u);

    countAllocations([&]() { std::free(p); });
    EXPECT_EQ(s_allocations, 0u);
    EXPECT_EQ(s_frees, 1u);

    float* volatile f = nullptr;
    countAllocations([&]() {
        f = new float[16];
        delete[] f;
    });
    EXPECT_EQ(s_allocations, 1u);
    EXPECT_EQ(s_frees, 1u);
}

TEST(Audio_ReverbTests, ProcessAllocatesNothing_ConstantBlockSize)
{
    ASSERT_TRUE(installAllocationHooks());

    for (audioch_t channels : { 1, 2 }) {
        expectNoAllocations(*makeReverb(makeSpec(48000, channels)), channels, CONSTANT_BLOCKS);
    }
}

TEST(Audio_ReverbTests, ProcessAllocatesNothing_ChangingBlockSizes)
{
    ASSERT_TRUE(installAllocationHooks());

    for (audioch_t channels : { 1, 2 }) {
        expectNoAllocations(*makeReverb(makeSpec(44100, channels)), channels, CHANGING_BLOCKS);
        expectNoAllocations(*makeReverb(makeSpec(44100, channels, 8192)), channels, CHANGING_BLOCKS);
    }
}

TEST(Audio_ReverbTests, ProcessAllocatesNothing_BlockLargerThanPrepared)
{
    ASSERT_TRUE(installAllocationHooks());

    for (audioch_t channels : { 1, 2 }) {
        expectNoAllocations(*makeReverb(makeSpec(48000, channels)), channels, OVERSIZED_BLOCKS);
    }
}

//! The memory taken with the output spec is enough for every quality, also when it is changed later
TEST(Audio_ReverbTests, ProcessAllocatesNothing_EveryQualityAndBranch)
{
    ASSERT_TRUE(installAllocationHooks());

    ReverbPtr reverb = makeReverb(makeSpec(48000, 2));
    useEveryBranch(*reverb);

    for (float quality : { 4.f, 1.f, 2.f, 3.f, 4.f }) {
        countAllocations([&]() { setParameter(*reverb, QUALITY, quality); });
        EXPECT_EQ(s_allocations, 0u) << "quality " << quality;
        EXPECT_EQ(s_frees, 0u) << "quality " << quality;

        expectNoAllocations(*reverb, 2, CHANGING_BLOCKS);
        expectNoAllocations(*reverb, 2, OVERSIZED_BLOCKS);
    }

    setParameter(*reverb, LATE_LEVEL, -60.f); // the late part muted, once its ramp has ended
    expectNoAllocations(*reverb, 2, CHANGING_BLOCKS);
}

#endif // REVERB_TESTS_COUNT_ALLOCATIONS

//! Every existing score must sound as it did
TEST(Audio_ReverbTests, SameOutputAsBeforeTheRepair)
{
    const bool print = std::getenv("REVERB_TESTS_PRINT_REFERENCE") != nullptr;

    for (const Reference& ref : REFERENCES) {
        const std::vector<float> out = renderReference(ref);

        if (print) {
            std::stringstream ss;
            ss << "    { " << ref.sampleRate << ", " << int(ref.channels) << ", " << (ref.isImpulse ? "true" : "false") << ", "
               << std::fixed << std::setprecision(1) << ref.quality << "f, 0x" << std::hex << std::setw(16) << std::setfill('0')
               << hashOf(out) << "ull,\n      { " << std::scientific << std::setprecision(8);
            for (size_t i = 0; i < PROBES; ++i) {
                ss << out[probeIndex(i, out.size())] << "f" << (i + 1 < PROBES ? ", " : " } },");
            }
            std::cout << ss.str() << std::endl;
            continue;
        }

        SCOPED_TRACE(::testing::Message() << ref.sampleRate << " Hz, " << int(ref.channels) << " channels, "
                                          << (ref.isImpulse ? "impulse" : "noise") << ", quality " << ref.quality);

        //! Bit for bit where the reference was made. Elsewhere a fused multiply-add or another maths library
        //! rounds differently (up to 1e-5 with -march=haswell, for the old code as for the new), so only the probes
#if defined(__linux__) && defined(__x86_64__) && !defined(__FMA__)
        EXPECT_EQ(hashOf(out), ref.hash);
#endif
        for (size_t i = 0; i < PROBES; ++i) {
            EXPECT_NEAR(out[probeIndex(i, out.size())], ref.probes[i], 5e-5f) << "probe " << i;
        }
        EXPECT_GT(peak(out, out.size() * 9 / 10), 0.f); // the tail is still there at the end
    }
}

//! A block of another size used to reset the reverb, which cut its tail
TEST(Audio_ReverbTests, ChangingBlockSizesKeepTheTail)
{
    for (audioch_t channels : { 1, 2 }) {
        SCOPED_TRACE(::testing::Message() << int(channels) << " channels");

        const OutputSpec spec = makeSpec(48000, channels);
        const std::vector<float> in = noiseBurst(spec.sampleRate, spec.sampleRate / 8, channels);
        const std::vector<float> expected = render(*makeReverb(spec), in, channels, { 512 });

        EXPECT_TRUE(sameBits(render(*makeReverb(spec), in, channels, CHANGING_BLOCKS), expected));
        EXPECT_TRUE(sameBits(render(*makeReverb(spec), in, channels, OVERSIZED_BLOCKS), expected));

        // prepared for the largest of the blocks, so that none is processed in pieces
        const OutputSpec largeSpec = makeSpec(48000, channels, 8192);
        EXPECT_TRUE(sameBits(render(*makeReverb(largeSpec), in, channels, CHANGING_BLOCKS), expected));
    }
}

//! The end of an export: whole blocks, and a short last one
TEST(Audio_ReverbTests, ShortLastBlockKeepsTheTail)
{
    const OutputSpec spec = makeSpec(48000, 2);
    const samples_t frames = 20 * 512 + 100;
    const size_t lastBlock = 20 * 512 * 2;
    const std::vector<float> in = noiseBurst(frames, 4800, 2);

    const std::vector<float> out = render(*makeReverb(spec), in, 2, { 512 });
    EXPECT_GT(peak(out, lastBlock), 1e-4f);
    EXPECT_TRUE(sameBits(out, render(*makeReverb(spec), in, 2, { frames })));
}

TEST(Audio_ReverbTests, SameOutputAfterResetAsFromAFreshInstance)
{
    for (float quality : { 1.f, 2.f, 3.f, 4.f }) {
        SCOPED_TRACE(::testing::Message() << "quality " << quality);

        const OutputSpec spec = makeSpec(48000, 2);
        const std::vector<float> in = noiseBurst(24000, 6000, 2);

        ReverbPtr fresh = makeReverb(spec);
        setParameter(*fresh, QUALITY, quality);
        const std::vector<float> expected = render(*fresh, in, 2, { 512 });

        ReverbPtr used = makeReverb(spec);
        setParameter(*used, QUALITY, quality);
        // loud, and not a whole number of modulation steps
        render(*used, noise(2 * 10007, 1.f, 2), 2, { 512 });
        used->resetState();

        EXPECT_TRUE(sameBits(render(*used, in, 2, { 512 }), expected));
    }
}

TEST(Audio_ReverbTests, SilenceAfterResetIsExactlySilent)
{
    ReverbPtr reverb = makeReverb(makeSpec(48000, 2));
    const std::vector<float> loud = render(*reverb, noise(2 * 10007, 1.f), 2, { 512 });
    ASSERT_GT(peak(loud, loud.size() / 2), 0.f);

    reverb->resetState();

    EXPECT_EQ(peak(render(*reverb, std::vector<float>(2 * 24000, 0.f), 2, { 512, 37 }), 0), 0.f);
}

//! Another sample rate leaves nothing of the old one behind
TEST(Audio_ReverbTests, SameOutputAfterANewSampleRateAsFromAFreshInstance)
{
    const std::vector<float> in = noiseBurst(24000, 6000, 2);
    const std::vector<float> expected = render(*makeReverb(makeSpec(48000, 2)), in, 2, { 512 });

    ReverbPtr used = makeReverb(makeSpec(44100, 2));
    render(*used, noise(2 * 10007, 1.f, 2), 2, { 512 });
    used->setOutputSpec(makeSpec(48000, 2));

    EXPECT_TRUE(sameBits(render(*used, in, 2, { 512 }), expected));
}
