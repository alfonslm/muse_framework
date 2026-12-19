/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore Studio
 * Music Composition & Notation
 *
 * Copyright (C) 2025 MuseScore Limited and others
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

#include <optional>

#include "audio/common/iaudiotaskscheduler.h"
#include "global/async/asyncable.h"

#include "audio/iaudiodrivercontroller.h"

#include "modularity/ioc.h"
#include "audio/main/iaudioconfiguration.h"
#include "audio/main/internal/iaudiodriverfactory.h"
#include "audio/common/rpc/irpcchannel.h"

namespace muse::audio {
class AudioDriverController : public IAudioDriverController, public async::Asyncable
{
public:
    GlobalInject<IAudioConfiguration> configuration;
    GlobalInject<IAudioDriverFactory> audioDriverFactory;
    GlobalInject<rpc::IRpcChannel> rpcChannel;

public:
    AudioDriverController();

    std::vector<std::string> availableAudioDrivers() const override;

    std::string currentAudioDriverName() const override;
    void changeCurrentAudioDriver(const std::string& name) override;
    async::Notification currentAudioDriverChanged() const override;

    // Current driver operation
    AudioDeviceList availableOutputDevices() const override;
    async::Notification availableOutputDevicesChanged() const override;

    bool open(const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) override;
    void close() override;
    bool isOpened() const override;

    const IAudioDriver::Spec& activeSpec() const override;
    async::Channel<IAudioDriver::Spec> activeSpecChanged() const override;

    AudioDeviceID outputDevice() const override;
    bool selectOutputDevice(const AudioDeviceID& deviceId) override;
    async::Notification outputDeviceChanged() const override;

    std::vector<samples_t> availableOutputDeviceBufferSizes() const override;
    void changeBufferSize(samples_t samples) override;
    async::Notification outputDeviceBufferSizeChanged() const override;

    //! FontDaw (FD-282)
    bool setBufferSizeOverride(std::optional<samples_t> samples) override;
    std::optional<samples_t> bufferSizeOverride() const override;
    async::Channel<BufferSizeOverrideDropReason> bufferSizeOverrideDropped() const override;

    std::vector<sample_rate_t> availableOutputDeviceSampleRates() const override;
    void changeSampleRate(sample_rate_t sampleRate) override;
    async::Notification outputDeviceSampleRateChanged() const override;

    IAudioTaskSchedulerPtr getAudioTaskScheduler() const;

private:
    IAudioDriverPtr createDriver(const std::string& name) const;
    void setNewDriver(IAudioDriverPtr newDriver);

    void handleOutputDeviceChange();
    bool switchToDefaultAudioDriver(IAudioDriver::Spec* activeSpec = nullptr);
    bool reopenWithSpec(const IAudioDriver::Spec& spec);
    AudioDeviceID fallbackOutputDevice() const; // FontDaw (FD-230)
    bool isOutputDeviceAvailable(const AudioDeviceID& deviceId) const; // FontDaw (FD-230)
    void updateOutputSpec();
    void dropBufferSizeOverride(BufferSizeOverrideDropReason reason); // FontDaw (FD-282)
    samples_t savedBufferSize() const; // FontDaw (FD-282)
    void setOverrideValue(std::optional<samples_t> samples); // FontDaw (FD-282)

    IAudioDriver::Callback m_callback;
    IAudioTaskSchedulerPtr m_audioTaskScheduler;
    IAudioDriverPtr m_audioDriver;
    async::Notification m_currentAudioDriverChanged;
    IAudioDriver::Spec m_lastValidSpec;
    async::Notification m_availableOutputDevicesChanged;
    async::Channel<IAudioDriver::Spec> m_activeSpecChanged;
    async::Notification m_outputDeviceChanged;
    async::Notification m_outputDeviceBufferSizeChanged;
    async::Notification m_outputDeviceSampleRateChanged;

    bool m_retryOpenDevice = false;

    //! FontDaw (FD-282): used for every open while set, never saved
    std::optional<samples_t> m_bufferSizeOverride;
    //! FontDaw (FD-282): counts every write of the override; a queued drop notice checks it is still current
    uint64_t m_bufferSizeOverrideGeneration = 0;
    async::Channel<BufferSizeOverrideDropReason> m_bufferSizeOverrideDropped;
    //! FontDaw (FD-282): the override was cleared while the driver was closed; the next reopen uses the saved size
    bool m_restoreSavedSizeOnReopen = false;

    //! FontDaw (FD-242): the driver in use, which differs from the saved one while the app runs on a
    //! fallback driver. Empty until a driver was opened.
    std::string m_activeAudioDriverName;
};
}
