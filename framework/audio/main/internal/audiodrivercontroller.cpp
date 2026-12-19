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

#include "audiodrivercontroller.h"

#include "common/audiotaskscheduler.h"
#include "common/iaudiotaskscheduler.h"
#include "common/outputlatency.h"
#include "common/audiodropouts.h"
#include "global/async/async.h"

#include "audio/driver/platform/dummy/dummyaudiodriver.h"

#include "log.h"

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::rpc;

AudioDriverController::AudioDriverController()
    : m_audioTaskScheduler(std::make_shared<AudioTaskScheduler>())
{
}

std::vector<std::string> AudioDriverController::availableAudioDrivers() const
{
    return audioDriverFactory()->availableAudioDrivers();
}

void AudioDriverController::setNewDriver(IAudioDriverPtr newDriver)
{
    if (m_audioDriver) {
        // unsubscribe
        m_audioDriver->availableOutputDevicesChanged().disconnect(this);
        m_audioDriver->activeSpecChanged().disconnect(this);
    }

    m_audioDriver = newDriver;

    //! NOTE The latency measured by the previous driver is not relevant anymore
    //! (and the new driver might not measure it at all)
    OutputLatency::reset();
    //! FontDaw (FD-284): the dropouts of the previous driver are not relevant either
    AudioDropouts::reset();

    if (m_audioDriver) {
        // subscribe
        m_audioDriver->availableOutputDevicesChanged().onNotify(this, [this]() {
            async::Async::call(this, [this]() {
                LOGI() << "Available output devices changed, checking connection...";
                handleOutputDeviceChange();
                m_availableOutputDevicesChanged.notify();
            });
        });

        m_audioDriver->activeSpecChanged().onReceive(this, [this](const IAudioDriver::Spec& spec) {
            if (spec.isValid()) {
                m_lastValidSpec = spec;
            } else {
                LOGW() << "Driver reported an invalid spec";
            }

            m_activeSpecChanged.send(spec);

            //! FontDaw: the saved device is the user's choice and is not overwritten here: a driver also
            //! reports the device it fell back to (FD-230). It is saved where the user chooses a device
            //! (selectOutputDevice, changeCurrentAudioDriver).
            async::Async::call(this, [this]() {
                m_outputDeviceChanged.notify();
                m_outputDeviceBufferSizeChanged.notify();
                m_outputDeviceSampleRateChanged.notify();

                updateOutputSpec();
            });
        });
    }

    auto audioWorkgroupSource = std::dynamic_pointer_cast<AudioTaskScheduler>(m_audioTaskScheduler);
    if (audioWorkgroupSource) {
        audioWorkgroupSource->setAudioDriver(m_audioDriver);
    }
}

std::string AudioDriverController::currentAudioDriverName() const
{
    //! FontDaw (FD-242): the driver in use; the saved one only until a driver is opened
    if (!m_activeAudioDriverName.empty()) {
        return m_activeAudioDriverName;
    }
    return configuration()->currentAudioDriverName();
}

IAudioDriverPtr AudioDriverController::createDriver(const std::string& name) const
{
    if (configuration()->isOutputDisabled()) {
        return audioDriverFactory()->createDriver(DummyAudioDriver::NAME);
    }

    return audioDriverFactory()->createDriver(name);
}

void AudioDriverController::changeCurrentAudioDriver(const std::string& name)
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return;
    }

    if (m_audioDriver->isOpened()) {
        m_audioDriver->close();
    }

    IAudioDriverPtr driver = createDriver(name);
    setNewDriver(driver);
    m_audioDriver->init();
    LOGI() << "Used audio driver: " << m_audioDriver->name();

    // reset to default
    IAudioDriver::Spec spec;
    spec.output = configuration()->defaultOutputSpec();
    spec.callback = m_callback;

    bool ok = false; //! FontDaw (FD-282)
    if (m_audioDriver && !m_audioDriver->defaultDevice().empty()) {
        spec.deviceId = DEFAULT_DEVICE_ID;
        ok = m_audioDriver->open(spec, nullptr);
        if (!ok) {
            LOGE() << "Failed to open audio driver: " << name;
        }
    } else {
        LOGW() << "No devices for " << name;
    }

    //! FontDaw (FD-282): the new driver was opened at the default spec, without the override
    dropBufferSizeOverride(BufferSizeOverrideDropReason::DriverChanged);

    //! FontDaw (FD-282): opened at the default spec, so a pending restore is done or moot. When the
    //! open failed, the spec kept for a reopen may still carry the old size, so the flag stays
    if (ok) {
        m_restoreSavedSizeOnReopen = false;
    }

    //! FontDaw: choosing another driver resets the device to the system default (FD-230)
    configuration()->setAudioOutputDeviceId(DEFAULT_DEVICE_ID);
    configuration()->setCurrentAudioDriverName(name);
    m_activeAudioDriverName = name;
    m_currentAudioDriverChanged.notify();
    m_availableOutputDevicesChanged.notify();
}

async::Notification AudioDriverController::currentAudioDriverChanged() const
{
    return m_currentAudioDriverChanged;
}

AudioDeviceList AudioDriverController::availableOutputDevices() const
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return {};
    }
    return m_audioDriver->availableOutputDevices();
}

async::Notification AudioDriverController::availableOutputDevicesChanged() const
{
    return m_availableOutputDevicesChanged;
}

bool AudioDriverController::open(const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec)
{
    m_callback = spec.callback;

    //! FontDaw (FD-242): every start tries the saved driver, also after a fallback in an earlier run
    const std::string currentAudioDriverName = configuration()->currentAudioDriverName();
    IAudioDriverPtr driver = createDriver(currentAudioDriverName);
    driver->init();
    setNewDriver(driver);
    m_activeAudioDriverName = currentAudioDriverName;

    //! FontDaw (FD-282): the override, if set, is part of the spec this open uses; on a refusal the same
    //! device is tried at the saved size, then the default device at the saved size, then the default
    //! driver at its default spec
    IAudioDriver::Spec openSpec = spec;
    if (m_bufferSizeOverride) {
        openSpec.output.samplesPerChannel = *m_bufferSizeOverride;
    }

    LOGI() << "Trying to open audio driver: " << m_audioDriver->name() << ", " << openSpec;
    bool ok = m_audioDriver->open(openSpec, activeSpec);
    if (!ok && m_bufferSizeOverride) {
        //! FontDaw (FD-282): the device may refuse the override; retry once on the same device at the saved size
        openSpec.output.samplesPerChannel = savedBufferSize();
        LOGW() << "Failed to open with the buffer size override, retrying with " << openSpec;
        ok = m_audioDriver->open(openSpec, activeSpec);
        if (ok) {
            dropBufferSizeOverride(BufferSizeOverrideDropReason::Refused);
        }
    }
    if (!ok) {
        // reset to default device; without the override (at the saved size)
        IAudioDriver::Spec defaultDeviceSpec = openSpec;
        if (m_bufferSizeOverride) {
            defaultDeviceSpec.output.samplesPerChannel = savedBufferSize();
        }
        defaultDeviceSpec.deviceId = fallbackOutputDevice();
        LOGW() << "Failed to open device: " << openSpec.deviceId << ", falling back to default: " << defaultDeviceSpec.deviceId;
        ok = m_audioDriver->open(defaultDeviceSpec, activeSpec);
        if (ok) {
            dropBufferSizeOverride(BufferSizeOverrideDropReason::DeviceFallback);
        }
    }

    if (!ok) {
        ok = switchToDefaultAudioDriver(activeSpec);
    }

    if (ok) {
        m_restoreSavedSizeOnReopen = false; //! FontDaw (FD-282)
        LOGI() << "Opened audio driver: " << m_audioDriver->name() << ", " << m_audioDriver->activeSpec();
    } else {
        LOGE() << "Failed to open any audio driver, last tried: " << m_audioDriver->name();
    }

    return ok;
}

void AudioDriverController::close()
{
    if (m_audioDriver) {
        m_audioDriver->close();
    }
}

bool AudioDriverController::isOpened() const
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return false;
    }
    return m_audioDriver->isOpened();
}

const IAudioDriver::Spec& AudioDriverController::activeSpec() const
{
    IF_ASSERT_FAILED(m_audioDriver) {
        static IAudioDriver::Spec dummy;
        return dummy;
    }
    return m_audioDriver->activeSpec();
}

async::Channel<IAudioDriver::Spec> AudioDriverController::activeSpecChanged() const
{
    return m_activeSpecChanged;
}

AudioDeviceID AudioDriverController::outputDevice() const
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return AudioDeviceID();
    }
    return m_audioDriver->activeSpec().deviceId;
}

bool AudioDriverController::selectOutputDevice(const AudioDeviceID& deviceId)
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return false;
    }

    // Audio has never been started yet
    if (!m_audioDriver->isOpened() && !m_lastValidSpec.isValid()) {
        configuration()->setAudioOutputDeviceId(deviceId);
        return true;
    }

    IAudioDriver::Spec spec;
    spec.deviceId = deviceId;
    spec.callback = m_callback;
    spec.output = configuration()->desiredOutputSpec();
    //! FontDaw (FD-282): the override, if set, replaces the saved size
    if (m_bufferSizeOverride) {
        spec.output.samplesPerChannel = *m_bufferSizeOverride;
    }

    LOGI() << "Trying to change output device to " << spec;

    bool ok = reopenWithSpec(spec);
    if (!ok && m_bufferSizeOverride) {
        //! FontDaw (FD-282): the new device may refuse the override; try once at the saved size
        spec.output.samplesPerChannel = savedBufferSize();
        LOGW() << "Failed to open with the buffer size override, retrying with " << spec;
        ok = reopenWithSpec(spec);
        if (ok) {
            dropBufferSizeOverride(BufferSizeOverrideDropReason::Refused);
        }
    }

    if (ok) {
        m_restoreSavedSizeOnReopen = false; //! FontDaw (FD-282)
        //! FontDaw: only the user's choice is saved, never a fallback (FD-230)
        configuration()->setAudioOutputDeviceId(deviceId);
    }

    return ok;
}

//! FontDaw (FD-230): the device to use when the requested one can't be opened. The "System default"
//! entry follows whatever the OS has selected, also when that changes later, so it is preferred over
//! the concrete device the driver reports as default (WASAPI reports the default endpoint's ID).
AudioDeviceID AudioDriverController::fallbackOutputDevice() const
{
    if (isOutputDeviceAvailable(DEFAULT_DEVICE_ID)) {
        return DEFAULT_DEVICE_ID;
    }

    return m_audioDriver->defaultDevice();
}

bool AudioDriverController::isOutputDeviceAvailable(const AudioDeviceID& deviceId) const
{
    for (const AudioDevice& device : m_audioDriver->availableOutputDevices()) {
        if (device.id == deviceId) {
            return true;
        }
    }

    return false;
}

async::Notification AudioDriverController::outputDeviceChanged() const
{
    return m_outputDeviceChanged;
}

void AudioDriverController::handleOutputDeviceChange()
{
    if (!m_audioDriver->isOpened() && !m_retryOpenDevice) {
        return;
    }

    // Some drivers reset their internal spec to a blank state after a failed open attempt, so fall
    // back to the last spec that was actually confirmed to work
    IAudioDriver::Spec spec = m_audioDriver->activeSpec();
    bool usingDefaultSpec = false; //! FontDaw (FD-282)
    if (!spec.isValid()) {
        if (m_lastValidSpec.isValid()) {
            LOGW() << "Active spec is invalid, using last valid spec";
            spec = m_lastValidSpec;
        } else {
            LOGW() << "Active spec is invalid, using default spec";
            spec.deviceId = DEFAULT_DEVICE_ID;
            spec.output = configuration()->defaultOutputSpec();
            spec.callback = m_callback;
            usingDefaultSpec = true;
        }
    }

    //! FontDaw (FD-282): the last resort default spec never takes the override
    const bool overrideApplied = m_bufferSizeOverride.has_value() && !usingDefaultSpec;
    if (overrideApplied) {
        spec.output.samplesPerChannel = *m_bufferSizeOverride;
    } else if (!m_bufferSizeOverride && !usingDefaultSpec && m_restoreSavedSizeOnReopen) {
        //! FontDaw (FD-282): the override was cleared while the driver was closed; the spec is still the
        //! one with the override, so bring back the saved size
        spec.output.samplesPerChannel = savedBufferSize();
    }

    //! FontDaw (FD-230): after a fallback, go back to the device the user chose once it is there again
    const AudioDeviceID savedDeviceId = configuration()->audioOutputDeviceId();
    if (!savedDeviceId.empty() && savedDeviceId != spec.deviceId && isOutputDeviceAvailable(savedDeviceId)) {
        LOGI() << "Saved output device is available again: " << savedDeviceId;
        spec.deviceId = savedDeviceId;
    }

    LOGI() << "Reopening output device, " << spec;

    m_audioDriver->close();
    bool ok = m_audioDriver->open(spec, nullptr);
    if (!ok && overrideApplied) {
        //! FontDaw (FD-282): the device may refuse the override; retry once on the same device at the saved
        //! size. From here on the override is no longer in the spec, so it is dropped (and reported)
        spec.output.samplesPerChannel = savedBufferSize();
        LOGW() << "Failed to reopen device with the buffer size override, retrying with " << spec;
        ok = m_audioDriver->open(spec, nullptr);
        dropBufferSizeOverride(ok ? BufferSizeOverrideDropReason::Refused : BufferSizeOverrideDropReason::DeviceFallback);
    }
    if (!ok) {
        // reset to default device
        LOGW() << "Failed to reopen device: " << spec.deviceId << ", falling back to default";
        spec.deviceId = fallbackOutputDevice();
        ok = m_audioDriver->open(spec, nullptr);
        if (!ok) {
            LOGE() << "Failed to reopen default device on " << m_audioDriver->name() << ", switching to default audio driver";
            ok = switchToDefaultAudioDriver();
        }
    }

    if (usingDefaultSpec) {
        //! FontDaw (FD-282): the default spec never takes the override, so it is not in effect: drop it
        //! (whatever the result of the open), so the controller never reports one that is not in effect
        dropBufferSizeOverride(BufferSizeOverrideDropReason::DeviceFallback);
    }

    if (ok) {
        m_restoreSavedSizeOnReopen = false; //! FontDaw (FD-282)
        LOGI() << "Reopened output device: " << m_audioDriver->activeSpec();
    } else {
        LOGE() << "Failed to reopen output device, will retry on next device list change";
    }

    m_retryOpenDevice = !ok;
}

bool AudioDriverController::switchToDefaultAudioDriver(IAudioDriver::Spec* activeSpec)
{
    const std::string defaultAudioDriverName = configuration()->defaultAudioDriverName();
    const std::string currentAudioDriverName = this->currentAudioDriverName();

    if (defaultAudioDriverName == currentAudioDriverName) {
        LOGE() << "Already on the default audio driver: " << defaultAudioDriverName << ", cannot fall back further";
        return false;
    }

    LOGW() << "Switching from " << currentAudioDriverName << " to default audio driver: " << defaultAudioDriverName;

    IAudioDriverPtr defaultDriver = createDriver(defaultAudioDriverName);
    defaultDriver->init();
    setNewDriver(defaultDriver);

    IAudioDriver::Spec defSpec;
    defSpec.deviceId = DEFAULT_DEVICE_ID;
    defSpec.output = configuration()->defaultOutputSpec();
    defSpec.callback = m_callback;

    bool ok = m_audioDriver->open(defSpec, activeSpec);

    //! FontDaw (FD-282): the default driver was opened at the default spec, without the override
    dropBufferSizeOverride(BufferSizeOverrideDropReason::DeviceFallback);

    //! FontDaw (FD-282): after the drop (which sets the flag): opened at the default spec, so a pending
    //! restore is done or moot. When the open failed, the flag stays for the next reopen
    if (ok) {
        m_restoreSavedSizeOnReopen = false;
    }

    if (ok) {
        //! FontDaw (FD-242): the fallback is for this run only; the saved driver stays the user's
        //! choice and is tried again at the next start
        m_activeAudioDriverName = defaultAudioDriverName;
        m_currentAudioDriverChanged.notify();
        LOGI() << "Successfully switched to default audio driver: " << defaultAudioDriverName;
    } else {
        LOGE() << "Failed to open default audio driver: " << defaultAudioDriverName;
    }

    return ok;
}

bool AudioDriverController::reopenWithSpec(const IAudioDriver::Spec& spec)
{
    // A failed reopen can blank the driver's spec
    IAudioDriver::Spec oldSpec = m_audioDriver->activeSpec();
    if (!oldSpec.isValid()) {
        oldSpec = m_lastValidSpec;
    }

    m_audioDriver->close();
    if (m_audioDriver->open(spec, nullptr)) {
        LOGI() << "Reopened with: " << spec;
        m_retryOpenDevice = false;
        return true;
    }

    LOGE() << "Failed to reopen with: " << spec << ", returning to: " << oldSpec;
    if (m_audioDriver->open(oldSpec, nullptr)) {
        LOGI() << "Restored previous spec: " << oldSpec;
        m_retryOpenDevice = false;
    } else {
        LOGE() << "Failed to restore previous spec: " << oldSpec << ", will retry on next device list change";
        m_retryOpenDevice = true;
    }

    return false;
}

void AudioDriverController::updateOutputSpec()
{
    if (!m_audioDriver->isOpened()) {
        return;
    }

    IAudioDriver::Spec activeSpec = m_audioDriver->activeSpec();
    rpcChannel()->send(rpc::make_request(rpc::GLOBAL_CTX_ID, MsgCode::SetOutputSpec, RpcPacker::pack(activeSpec.output)));
}

std::vector<samples_t> AudioDriverController::availableOutputDeviceBufferSizes() const
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return {};
    }
    return m_audioDriver->availableOutputDeviceBufferSizes();
}

void AudioDriverController::changeBufferSize(samples_t samples)
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return;
    }

    //! FontDaw (FD-282): the override wins while it is set; the saved size applies once it is cleared
    if (m_bufferSizeOverride) {
        LOGW() << "Buffer size override is set: saving " << samples << " without reopening";
        configuration()->setDriverBufferSize(samples);
        m_outputDeviceBufferSizeChanged.notify();
        return;
    }

    LOGI() << "Trying to change buffer size: " << samples;
    bool ok = true;

    if (m_audioDriver->isOpened()) {
        IAudioDriver::Spec spec = m_audioDriver->activeSpec();
        spec.output.samplesPerChannel = samples;
        ok = reopenWithSpec(spec);
    }

    if (ok) {
        updateOutputSpec();
        configuration()->setDriverBufferSize(samples);
        m_outputDeviceBufferSizeChanged.notify();
    } else {
        LOGE() << "Failed to change buffer size to: " << samples;
    }
}

async::Notification AudioDriverController::outputDeviceBufferSizeChanged() const
{
    return m_outputDeviceBufferSizeChanged;
}

//! FontDaw (FD-282)
bool AudioDriverController::setBufferSizeOverride(std::optional<samples_t> samples)
{
    if (samples && *samples == 0) {
        LOGE() << "Buffer size override of 0 samples is refused";
        return false;
    }

    if (samples == m_bufferSizeOverride) {
        return true;
    }

    //! The driver doesn't exist before the first open
    if (!m_audioDriver || !m_audioDriver->isOpened()) {
        // used by the next open
        if (!samples && m_bufferSizeOverride) {
            //! the spec kept for a reopen still carries the override: bring back the saved size then
            m_restoreSavedSizeOnReopen = true;
        } else if (samples) {
            m_restoreSavedSizeOnReopen = false;
        }
        setOverrideValue(samples);
        return true;
    }

    IAudioDriver::Spec spec = m_audioDriver->activeSpec();
    if (!spec.isValid()) {
        spec = m_lastValidSpec;
    }
    spec.output.samplesPerChannel = samples ? *samples : savedBufferSize();

    LOGI() << "Trying to set the buffer size override: " << (samples ? std::to_string(*samples) : std::string("none"));

    const bool ok = reopenWithSpec(spec);
    if (ok) {
        setOverrideValue(samples);
        m_restoreSavedSizeOnReopen = false;
        updateOutputSpec();
        m_outputDeviceBufferSizeChanged.notify();
    } else {
        LOGE() << "Failed to set the buffer size override";
    }

    return ok;
}

std::optional<samples_t> AudioDriverController::bufferSizeOverride() const
{
    return m_bufferSizeOverride;
}

async::Channel<BufferSizeOverrideDropReason> AudioDriverController::bufferSizeOverrideDropped() const
{
    return m_bufferSizeOverrideDropped;
}

void AudioDriverController::dropBufferSizeOverride(BufferSizeOverrideDropReason reason)
{
    if (!m_bufferSizeOverride) {
        return;
    }

    LOGI() << "Dropping the buffer size override: " << *m_bufferSizeOverride << ", reason: " << static_cast<int>(reason);
    setOverrideValue(std::nullopt);

    //! the spec kept for a reopen may still carry the override's size; the next successful open clears this
    m_restoreSavedSizeOnReopen = true;

    //! Queued: the subscribers see the controller's state after the reopen that caused the drop has finished
    const uint64_t generation = m_bufferSizeOverrideGeneration;
    async::Async::call(this, [this, reason, generation]() {
        if (m_bufferSizeOverrideGeneration != generation) {
            //! FontDaw (FD-282): a newer request superseded the dropped override; its reason would be stale
            return;
        }
        m_bufferSizeOverrideDropped.send(reason);
    });
}

//! FontDaw (FD-282): every write of the override goes through here, so a queued drop can tell it is stale
void AudioDriverController::setOverrideValue(std::optional<samples_t> samples)
{
    m_bufferSizeOverride = samples;
    ++m_bufferSizeOverrideGeneration;
}

//! FontDaw (FD-282): the size chosen in Preferences, as the rest of the controller reads it
samples_t AudioDriverController::savedBufferSize() const
{
    return configuration()->desiredOutputSpec().samplesPerChannel;
}

std::vector<sample_rate_t> AudioDriverController::availableOutputDeviceSampleRates() const
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return {};
    }
    return m_audioDriver->availableOutputDeviceSampleRates();
}

void AudioDriverController::changeSampleRate(sample_rate_t sampleRate)
{
    IF_ASSERT_FAILED(m_audioDriver) {
        return;
    }

    LOGI() << "Trying to change sampleRate: " << sampleRate;
    bool ok = true;

    if (m_audioDriver->isOpened()) {
        IAudioDriver::Spec spec = m_audioDriver->activeSpec();
        spec.output.sampleRate = sampleRate;
        ok = reopenWithSpec(spec);
    }

    if (ok) {
        updateOutputSpec();
        configuration()->setSampleRate(sampleRate);
        m_outputDeviceSampleRateChanged.notify();
    } else {
        LOGE() << "Failed to change sample rate to: " << sampleRate;
    }
}

async::Notification AudioDriverController::outputDeviceSampleRateChanged() const
{
    return m_outputDeviceSampleRateChanged;
}

IAudioTaskSchedulerPtr muse::audio::AudioDriverController::getAudioTaskScheduler() const
{
    return m_audioTaskScheduler;
}
