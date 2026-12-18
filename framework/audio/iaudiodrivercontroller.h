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

#include "iaudiodriver.h"

#include "modularity/imoduleinterface.h"

namespace muse::audio {
//! FontDaw (FD-282): why the controller dropped the buffer size override itself
enum class BufferSizeOverrideDropReason {
    Refused,        // the device refused the override and runs at the saved size
    DeviceFallback, // the device was lost or a fallback device/driver was opened at another size
    DriverChanged   // the user chose another audio driver (opened at the default spec)
};

class IAudioDriverController : MODULE_GLOBAL_INTERFACE
{
    INTERFACE_ID(IAudioDriverController)

public:
    virtual ~IAudioDriverController() = default;

    virtual std::vector<std::string> availableAudioDrivers() const = 0;

    virtual std::string currentAudioDriverName() const = 0;
    virtual void changeCurrentAudioDriver(const std::string& name) = 0;
    virtual async::Notification currentAudioDriverChanged() const = 0;

    // Current driver operation
    virtual AudioDeviceList availableOutputDevices() const = 0;
    virtual async::Notification availableOutputDevicesChanged() const = 0;

    virtual bool open(const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) = 0;
    virtual void close() = 0;
    virtual bool isOpened() const = 0;

    virtual const IAudioDriver::Spec& activeSpec() const = 0;
    virtual async::Channel<IAudioDriver::Spec> activeSpecChanged() const = 0;

    virtual AudioDeviceID outputDevice() const = 0;
    virtual bool selectOutputDevice(const AudioDeviceID& deviceId) = 0;
    virtual async::Notification outputDeviceChanged() const = 0;

    virtual std::vector<samples_t> availableOutputDeviceBufferSizes() const = 0;
    virtual void changeBufferSize(samples_t samples) = 0;
    virtual async::Notification outputDeviceBufferSizeChanged() const = 0;

    //! FontDaw (FD-282): a buffer size used for every open while it is set, and never saved.
    //! std::nullopt clears it and reopens at the saved size. Returns false when the device refused;
    //! the driver is then back at the spec it had, and the previous override is kept.
    //! If the restore also fails, the driver is left closed until the next device-list change (as for
    //! any reopen). 0 is refused (returns false).
    virtual bool setBufferSizeOverride(std::optional<samples_t> samples) = 0;
    virtual std::optional<samples_t> bufferSizeOverride() const = 0;
    //! FontDaw (FD-282): the controller dropped the override itself; delivered on the main thread's
    //! message queue, after the reopen that caused it has finished and the controller's state
    //! (driver, device, spec) is settled. Not delivered when a newer override was set before it arrived.
    virtual async::Channel<BufferSizeOverrideDropReason> bufferSizeOverrideDropped() const = 0;

    virtual std::vector<sample_rate_t> availableOutputDeviceSampleRates() const = 0;
    virtual void changeSampleRate(sample_rate_t sampleRate) = 0;
    virtual async::Notification outputDeviceSampleRateChanged() const = 0;
};
}
