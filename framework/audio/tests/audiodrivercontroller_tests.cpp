/*
 * SPDX-License-Identifier: GPL-3.0-only
 * MuseScore-CLA-applies
 *
 * MuseScore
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

#include <gmock/gmock.h>

#include <map>

#include "async/asyncable.h"
#include "async/processevents.h"

#include "audio/common/rpc/rpcpacker.h"
#include "audio/main/internal/audiodrivercontroller.h"

#include "mocks/audioconfigurationmock.h"
#include "mocks/audiodriverfactorymock.h"
#include "mocks/audiodrivermock.h"
#include "mocks/rpcchannelmock.h"

using ::testing::_;
using ::testing::Assign;
using ::testing::AtLeast;
using ::testing::DoAll;
using ::testing::Invoke;
using ::testing::NiceMock;
using ::testing::Return;
using ::testing::ReturnRef;

using namespace muse;
using namespace muse::audio;
using namespace muse::audio::rpc;

namespace {
const std::string CURRENT_DRIVER_NAME("ASIO");
const std::string DEFAULT_DRIVER_NAME("WASAPI");

const AudioDeviceID HEADPHONES("headphones");
const AudioDeviceID SPEAKERS("speakers");

const OutputSpec DEFAULT_OUTPUT_SPEC { 44100, 1024, 2 };
const OutputSpec DESIRED_OUTPUT_SPEC { 48000, 512, 2 };

MATCHER_P2(SpecIs, deviceId, output, "")
{
    return arg.deviceId == deviceId && arg.output == output && arg.callback != nullptr;
}

MATCHER_P(SetOutputSpecRequest, output, "")
{
    OutputSpec sentOutput;
    return arg.code == MsgCode::SetOutputSpec && RpcPacker::unpack(arg.data, sentOutput) && sentOutput == output;
}
}

namespace muse::audio {
class Audio_AudioDriverControllerTests : public ::testing::Test, public async::Asyncable
{
protected:
    struct Driver {
        std::shared_ptr<NiceMock<AudioDriverMock> > mock;
        IAudioDriver::Spec activeSpec;
        bool opened = false;
        async::Channel<IAudioDriver::Spec> activeSpecChanged;
        async::Notification availableOutputDevicesChanged;
    };

    using DriverPtr = std::shared_ptr<Driver>;

    void SetUp() override
    {
        m_configuration = std::make_shared<NiceMock<AudioConfigurationMock> >();
        m_driverFactory = std::make_shared<NiceMock<AudioDriverFactoryMock> >();
        m_rpcChannel = std::make_shared<NiceMock<RpcChannelMock> >();

        m_currentDriver = makeDriver(CURRENT_DRIVER_NAME);
        m_defaultDriver = makeDriver(DEFAULT_DRIVER_NAME);

        m_callback = [](uint8_t*, int) {};

        ON_CALL(*m_configuration, currentAudioDriverName())
        .WillByDefault(Return(CURRENT_DRIVER_NAME));

        ON_CALL(*m_driverFactory, createDriver(_))
        .WillByDefault(Invoke([this](const std::string& name) -> IAudioDriverPtr {
            auto it = m_drivers.find(name);
            return it != m_drivers.end() ? it->second->mock : nullptr;
        }));

        m_controller = std::make_shared<AudioDriverController>();
        m_controller->configuration.set(m_configuration);
        m_controller->audioDriverFactory.set(m_driverFactory);
        m_controller->rpcChannel.set(m_rpcChannel);
    }

    DriverPtr makeDriver(const std::string& name)
    {
        DriverPtr driver = std::make_shared<Driver>();
        driver->mock = std::make_shared<NiceMock<AudioDriverMock> >();
        m_drivers[name] = driver;

        //! NOTE: emulates a real driver that tracks its state
        Driver* d = driver.get();

        ON_CALL(*d->mock, defaultDevice())
        .WillByDefault(Return(AudioDeviceID(DEFAULT_DEVICE_ID)));
        ON_CALL(*d->mock, isOpened())
        .WillByDefault(Invoke([d]() {
            return d->opened;
        }));
        ON_CALL(*d->mock, activeSpec())
        .WillByDefault(ReturnRef(d->activeSpec));
        ON_CALL(*d->mock, activeSpecChanged())
        .WillByDefault(Return(d->activeSpecChanged));
        ON_CALL(*d->mock, availableOutputDevicesChanged())
        .WillByDefault(Return(d->availableOutputDevicesChanged));

        ON_CALL(*d->mock, open(_, _))
        .WillByDefault(Invoke([d](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
            d->opened = true;
            d->activeSpec = spec;
            if (activeSpec) {
                *activeSpec = spec;
            }

            d->activeSpecChanged.send(spec);
            return true;
        }));
        ON_CALL(*d->mock, close())
        .WillByDefault(Invoke([d]() {
            d->opened = false;
        }));

        return driver;
    }

    void givenCurrentDriverIsDefault()
    {
        ON_CALL(*m_configuration, currentAudioDriverName())
        .WillByDefault(Return(DEFAULT_DRIVER_NAME));
        ON_CALL(*m_configuration, defaultAudioDriverName())
        .WillByDefault(Return(DEFAULT_DRIVER_NAME));
    }

    IAudioDriver::Spec makeSpec(const AudioDeviceID& deviceId) const
    {
        IAudioDriver::Spec spec;
        spec.deviceId = deviceId;
        spec.output = DESIRED_OUTPUT_SPEC;
        spec.callback = m_callback;
        return spec;
    }

    void givenOpened(const AudioDeviceID& deviceId)
    {
        ASSERT_TRUE(m_controller->open(makeSpec(deviceId), nullptr));
        async::processMessages();
    }

    //! NOTE: emulates a driver that closed and blanked its spec after a failed reopen
    void givenClosedWithBlankSpec(Driver& driver)
    {
        driver.opened = false;
        driver.activeSpec = IAudioDriver::Spec();
    }

    void countNotifications(async::Notification notification, int& count)
    {
        notification.onNotify(this, [&count]() {
            ++count;
        });
    }

    //! FontDaw (FD-282): the reasons of the dropped overrides, as delivered (queued) by the controller
    void subscribeDrops()
    {
        m_controller->bufferSizeOverrideDropped().onReceive(this, [this](BufferSizeOverrideDropReason reason) {
            m_drops.push_back(reason);
        });
    }

    //! FontDaw (FD-230): the devices the driver lists, and the device the user chose
    void givenDevices(Driver& driver, const AudioDeviceList& devices)
    {
        ON_CALL(*driver.mock, availableOutputDevices())
        .WillByDefault(Return(devices));
    }

    void givenSavedDevice(const AudioDeviceID& deviceId)
    {
        ON_CALL(*m_configuration, audioOutputDeviceId())
        .WillByDefault(Return(deviceId));
    }

    //! FontDaw (FD-282): while refuse is true every open of the driver fails and blanks its spec, as a real
    //! driver may; afterwards it opens as the fixture's default does
    void openOrRefuse(Driver& driver, const bool& refuse)
    {
        Driver* d = &driver;
        ON_CALL(*d->mock, open(_, _))
        .WillByDefault(Invoke([d, &refuse](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
            if (refuse) {
                d->opened = false;
                d->activeSpec = IAudioDriver::Spec();
                return false;
            }
            d->opened = true;
            d->activeSpec = spec;
            if (activeSpec) {
                *activeSpec = spec;
            }
            d->activeSpecChanged.send(spec);
            return true;
        }));
    }

    void notifyDevicesChanged(Driver& driver)
    {
        driver.availableOutputDevicesChanged.notify();
        async::processMessages();
    }

    std::shared_ptr<NiceMock<AudioConfigurationMock> > m_configuration;
    std::shared_ptr<NiceMock<AudioDriverFactoryMock> > m_driverFactory;
    std::shared_ptr<NiceMock<RpcChannelMock> > m_rpcChannel;

    std::map<std::string, DriverPtr> m_drivers;
    DriverPtr m_currentDriver;
    DriverPtr m_defaultDriver;

    IAudioDriver::Callback m_callback;

    std::vector<BufferSizeOverrideDropReason> m_drops; // FontDaw (FD-282)

    std::shared_ptr<AudioDriverController> m_controller;
};

TEST_F(Audio_AudioDriverControllerTests, AvailableAudioDrivers_ReturnsFactoryDrivers)
{
    //! [GIVEN] The factory provides two drivers
    const std::vector<std::string> drivers { CURRENT_DRIVER_NAME, DEFAULT_DRIVER_NAME };

    EXPECT_CALL(*m_driverFactory, availableAudioDrivers())
    .WillOnce(Return(drivers));

    //! [WHEN] Requesting the available drivers
    std::vector<std::string> result = m_controller->availableAudioDrivers();

    //! [THEN] The factory drivers are returned
    EXPECT_EQ(result, drivers);
}

TEST_F(Audio_AudioDriverControllerTests, Open_OpensRequestedDeviceOnCurrentDriver)
{
    //! [THEN] The current driver is created and opened with the requested device
    EXPECT_CALL(*m_driverFactory, createDriver(CURRENT_DRIVER_NAME));
    EXPECT_CALL(*m_currentDriver->mock, init());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The output spec is sent to the engine; the saved device is left as it is (FD-230)
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(_))
    .Times(0);
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(DESIRED_OUTPUT_SPEC), _));

    int outputDeviceChangedCount = 0;
    countNotifications(m_controller->outputDeviceChanged(), outputDeviceChangedCount);

    //! [WHEN] Opening the headphones
    IAudioDriver::Spec activeSpec;
    bool ok = m_controller->open(makeSpec(HEADPHONES), &activeSpec);
    async::processMessages();

    //! [THEN] The headphones are the active device
    EXPECT_TRUE(ok);
    EXPECT_THAT(activeSpec, SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), HEADPHONES);
    EXPECT_EQ(outputDeviceChangedCount, 1);
}

TEST_F(Audio_AudioDriverControllerTests, Open_FallsBackToDefaultDevice_WhenRequestedDeviceIsUnavailable)
{
    //! [GIVEN] The headphones can't be opened
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [THEN] The current driver is kept
    EXPECT_CALL(*m_driverFactory, createDriver(CURRENT_DRIVER_NAME));
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(_))
    .Times(0);

    //! [WHEN] Opening the headphones
    IAudioDriver::Spec activeSpec;
    bool ok = m_controller->open(makeSpec(HEADPHONES), &activeSpec);
    async::processMessages();

    //! [THEN] The default device is opened instead
    EXPECT_TRUE(ok);
    EXPECT_THAT(activeSpec, SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC));
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC));
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
    EXPECT_TRUE(m_controller->isOpened());
}

TEST_F(Audio_AudioDriverControllerTests, Open_SwitchesToDefaultDriver_WhenCurrentDriverFails)
{
    //! [GIVEN] The default driver and its output spec are configured
    ON_CALL(*m_configuration, defaultAudioDriverName())
    .WillByDefault(Return(DEFAULT_DRIVER_NAME));
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));

    //! [GIVEN] The current driver can't open any device
    ON_CALL(*m_currentDriver->mock, open(_, _))
    .WillByDefault(Return(false));

    //! [THEN] The default driver is opened with the default device
    EXPECT_CALL(*m_defaultDriver->mock, init());
    EXPECT_CALL(*m_defaultDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC), _));

    //! [THEN] The fallback driver is not saved (FD-242)
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(_))
    .Times(0);

    int currentAudioDriverChangedCount = 0;
    countNotifications(m_controller->currentAudioDriverChanged(), currentAudioDriverChangedCount);

    //! [WHEN] Opening the headphones
    IAudioDriver::Spec activeSpec;
    bool ok = m_controller->open(makeSpec(HEADPHONES), &activeSpec);
    async::processMessages();

    //! [THEN] The default driver is active
    EXPECT_TRUE(ok);
    EXPECT_THAT(activeSpec, SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC));
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC));
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
    EXPECT_EQ(currentAudioDriverChangedCount, 1);
    EXPECT_EQ(m_controller->currentAudioDriverName(), DEFAULT_DRIVER_NAME);
}

// FontDaw (FD-242)
TEST_F(Audio_AudioDriverControllerTests, Open_TriesSavedDriverAgain_AfterFallback)
{
    //! [GIVEN] The default driver and its output spec are configured
    ON_CALL(*m_configuration, defaultAudioDriverName())
    .WillByDefault(Return(DEFAULT_DRIVER_NAME));
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));

    //! [GIVEN] The saved (current) driver can't open any device at first
    bool currentDriverWorks = false;
    Driver* current = m_currentDriver.get();
    ON_CALL(*current->mock, open(_, _))
    .WillByDefault(Invoke([&currentDriverWorks, current](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
        if (!currentDriverWorks) {
            return false;
        }
        current->opened = true;
        current->activeSpec = spec;
        if (activeSpec) {
            *activeSpec = spec;
        }
        return true;
    }));

    //! [THEN] The saved driver is created at every start, and the fallback is never saved
    EXPECT_CALL(*m_driverFactory, createDriver(_))
    .Times(::testing::AnyNumber());
    EXPECT_CALL(*m_driverFactory, createDriver(CURRENT_DRIVER_NAME))
    .Times(2);
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(_))
    .Times(0);

    //! [GIVEN] The app started on the default driver after the fallback
    givenOpened(HEADPHONES);
    ASSERT_EQ(m_controller->currentAudioDriverName(), DEFAULT_DRIVER_NAME);
    m_controller->close();

    //! [GIVEN] The saved driver works again
    currentDriverWorks = true;

    //! [WHEN] Starting again
    bool ok = m_controller->open(makeSpec(HEADPHONES), nullptr);
    async::processMessages();

    //! [THEN] The saved driver is in use again
    EXPECT_TRUE(ok);
    EXPECT_TRUE(m_currentDriver->opened);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->currentAudioDriverName(), CURRENT_DRIVER_NAME);
}

TEST_F(Audio_AudioDriverControllerTests, Open_Fails_WhenDefaultDriverFails)
{
    //! [GIVEN] The current driver is the default one
    givenCurrentDriverIsDefault();

    //! [GIVEN] The driver can't open any device
    ON_CALL(*m_defaultDriver->mock, open(_, _))
    .WillByDefault(Return(false));

    //! [THEN] Only the default driver is created, no other driver is tried
    EXPECT_CALL(*m_driverFactory, createDriver(DEFAULT_DRIVER_NAME))
    .Times(1);
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(_))
    .Times(0);

    int currentAudioDriverChangedCount = 0;
    countNotifications(m_controller->currentAudioDriverChanged(), currentAudioDriverChangedCount);

    //! [WHEN] Opening the headphones
    bool ok = m_controller->open(makeSpec(HEADPHONES), nullptr);
    async::processMessages();

    //! [THEN] Nothing is opened
    EXPECT_FALSE(ok);
    EXPECT_FALSE(m_controller->isOpened());
    EXPECT_FALSE(m_controller->activeSpec().isValid());
    EXPECT_EQ(currentAudioDriverChangedCount, 0);
}

TEST_F(Audio_AudioDriverControllerTests, Close_ClosesDriver)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [THEN] The driver is closed
    EXPECT_CALL(*m_currentDriver->mock, close());

    //! [WHEN] Closing the controller
    m_controller->close();

    //! [THEN] The controller is closed
    EXPECT_FALSE(m_controller->isOpened());
}

TEST_F(Audio_AudioDriverControllerTests, ChangeCurrentAudioDriver_OpensDefaultDeviceOnNewDriver)
{
    //! [GIVEN] The default output spec is configured
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));

    //! [GIVEN] The headphones are opened on the current driver
    givenOpened(HEADPHONES);

    //! [GIVEN] Another driver is available
    const std::string NEW_DRIVER_NAME("DirectSound");
    DriverPtr newDriver = makeDriver(NEW_DRIVER_NAME);

    //! [THEN] The current driver is closed
    EXPECT_CALL(*m_currentDriver->mock, close());

    //! [THEN] The new driver is created and opened with the default device
    EXPECT_CALL(*m_driverFactory, createDriver(NEW_DRIVER_NAME));
    EXPECT_CALL(*newDriver->mock, init());
    EXPECT_CALL(*newDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC), _));

    //! [THEN] The new driver is saved, and the device is reset to the system default (FD-230)
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(NEW_DRIVER_NAME));
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(AudioDeviceID(DEFAULT_DEVICE_ID)));

    int currentAudioDriverChangedCount = 0;
    countNotifications(m_controller->currentAudioDriverChanged(), currentAudioDriverChangedCount);
    int availableOutputDevicesChangedCount = 0;
    countNotifications(m_controller->availableOutputDevicesChanged(), availableOutputDevicesChangedCount);

    //! [WHEN] Switching to the new driver
    m_controller->changeCurrentAudioDriver(NEW_DRIVER_NAME);
    async::processMessages();

    //! [THEN] The new driver is active
    EXPECT_FALSE(m_currentDriver->opened);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
    EXPECT_EQ(currentAudioDriverChangedCount, 1);
    EXPECT_EQ(availableOutputDevicesChangedCount, 1);
    EXPECT_EQ(m_controller->currentAudioDriverName(), NEW_DRIVER_NAME);
}

TEST_F(Audio_AudioDriverControllerTests, ChangeCurrentAudioDriver_DoesNotOpen_WhenNewDriverHasNoDevices)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [GIVEN] Another driver is available, but it has no devices
    const std::string NEW_DRIVER_NAME("DirectSound");
    DriverPtr newDriver = makeDriver(NEW_DRIVER_NAME);
    ON_CALL(*newDriver->mock, defaultDevice())
    .WillByDefault(Return(AudioDeviceID()));

    //! [THEN] The new driver isn't opened
    EXPECT_CALL(*newDriver->mock, open(_, _))
    .Times(0);

    //! [THEN] The new driver is still saved
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(NEW_DRIVER_NAME));

    int currentAudioDriverChangedCount = 0;
    countNotifications(m_controller->currentAudioDriverChanged(), currentAudioDriverChangedCount);

    //! [WHEN] Switching to the new driver
    m_controller->changeCurrentAudioDriver(NEW_DRIVER_NAME);
    async::processMessages();

    //! [THEN] Nothing is opened
    EXPECT_FALSE(m_controller->isOpened());
    EXPECT_EQ(currentAudioDriverChangedCount, 1);
}

TEST_F(Audio_AudioDriverControllerTests, SelectOutputDevice_ReopensDriverWithNewDevice)
{
    //! [GIVEN] The desired output spec is configured
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(DESIRED_OUTPUT_SPEC));

    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [THEN] The driver is reopened with the speakers
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The speakers are saved
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(SPEAKERS));

    int outputDeviceChangedCount = 0;
    countNotifications(m_controller->outputDeviceChanged(), outputDeviceChangedCount);

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The speakers are the active device
    EXPECT_TRUE(ok);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), SPEAKERS);
    EXPECT_EQ(outputDeviceChangedCount, 1);
}

TEST_F(Audio_AudioDriverControllerTests, SelectOutputDevice_RestoresPreviousDevice_WhenNewDeviceFails)
{
    //! [GIVEN] The desired output spec is configured
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(DESIRED_OUTPUT_SPEC));

    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [GIVEN] The speakers can't be opened
    ON_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [THEN] The speakers are tried, then the headphones are reopened
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The saved device isn't changed (FD-230)
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(_))
    .Times(0);

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The headphones are still the active device
    EXPECT_FALSE(ok);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), HEADPHONES);
}

TEST_F(Audio_AudioDriverControllerTests, SelectOutputDevice_OpensDriver_WhenClosedAfterFailure)
{
    //! [GIVEN] The desired output spec is configured
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(DESIRED_OUTPUT_SPEC));

    //! [GIVEN] The headphones were opened, then the driver closed after a failure
    givenOpened(HEADPHONES);
    givenClosedWithBlankSpec(*m_currentDriver);

    //! [THEN] The driver is opened with the speakers
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The speakers are saved
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(SPEAKERS));

    int outputDeviceChangedCount = 0;
    countNotifications(m_controller->outputDeviceChanged(), outputDeviceChangedCount);

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The speakers are the active device
    EXPECT_TRUE(ok);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC));
    EXPECT_EQ(outputDeviceChangedCount, 1);
}

TEST_F(Audio_AudioDriverControllerTests, SelectOutputDevice_RestoresLastValidSpec_WhenClosedAndNewDeviceFails)
{
    //! [GIVEN] The desired output spec is configured
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(DESIRED_OUTPUT_SPEC));

    //! [GIVEN] The headphones were opened, then the driver closed after a failure
    givenOpened(HEADPHONES);
    givenClosedWithBlankSpec(*m_currentDriver);

    //! [GIVEN] The speakers can't be opened
    ON_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [THEN] The speakers are tried, then the headphones are reopened with the last valid spec
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The saved device isn't changed (FD-230)
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(_))
    .Times(0);

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The headphones are the active device
    EXPECT_FALSE(ok);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
}

TEST_F(Audio_AudioDriverControllerTests, SelectOutputDevice_OnlySavesDevice_WhenAudioNeverStarted)
{
    //! [GIVEN] The current driver is the default one, and it can't open any device
    givenCurrentDriverIsDefault();
    ON_CALL(*m_defaultDriver->mock, open(_, _))
    .WillByDefault(Return(false));

    //! [GIVEN] Opening failed, so audio has never started
    ASSERT_FALSE(m_controller->open(makeSpec(HEADPHONES), nullptr));
    async::processMessages();

    //! [THEN] The driver isn't opened
    EXPECT_CALL(*m_defaultDriver->mock, open(_, _))
    .Times(0);

    //! [THEN] The speakers are saved
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(SPEAKERS));

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The selection succeeds, and the driver stays closed
    EXPECT_TRUE(ok);
    EXPECT_FALSE(m_controller->isOpened());
    EXPECT_FALSE(m_controller->activeSpec().isValid());
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_ReopensActiveDevice)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [THEN] The headphones are reopened
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    int availableOutputDevicesChangedCount = 0;
    countNotifications(m_controller->availableOutputDevicesChanged(), availableOutputDevicesChangedCount);

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The headphones are still the active device, and the change is forwarded
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
    EXPECT_EQ(m_controller->outputDevice(), HEADPHONES);
    EXPECT_EQ(availableOutputDevicesChangedCount, 1);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_FallsBackToDefaultDevice_WhenActiveDeviceIsGone)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [GIVEN] The headphones are disconnected
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [THEN] The headphones are tried, then the default device is opened
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The current driver is kept
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(_))
    .Times(0);

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The default device is active
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC));
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_SwitchesToDefaultDriver_WhenCurrentDriverFails)
{
    //! [GIVEN] The default driver and its output spec are configured
    ON_CALL(*m_configuration, defaultAudioDriverName())
    .WillByDefault(Return(DEFAULT_DRIVER_NAME));
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));

    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [GIVEN] The current driver can't open any device anymore
    ON_CALL(*m_currentDriver->mock, open(_, _))
    .WillByDefault(Return(false));

    //! [THEN] The default driver is opened with the default device
    EXPECT_CALL(*m_defaultDriver->mock, init());
    EXPECT_CALL(*m_defaultDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC), _));

    //! [THEN] The fallback driver is not saved (FD-242)
    EXPECT_CALL(*m_configuration, setCurrentAudioDriverName(_))
    .Times(0);

    int currentAudioDriverChangedCount = 0;
    countNotifications(m_controller->currentAudioDriverChanged(), currentAudioDriverChangedCount);

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The default driver is active
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC));
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
    EXPECT_EQ(currentAudioDriverChangedCount, 1);
    EXPECT_EQ(m_controller->currentAudioDriverName(), DEFAULT_DRIVER_NAME);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_DoesNotReopen_WhenDriverWasClosed)
{
    //! [GIVEN] The headphones were opened, then the controller was closed
    givenOpened(HEADPHONES);
    m_controller->close();

    //! [THEN] Nothing is reopened
    EXPECT_CALL(*m_currentDriver->mock, open(_, _))
    .Times(0);

    int availableOutputDevicesChangedCount = 0;
    countNotifications(m_controller->availableOutputDevicesChanged(), availableOutputDevicesChangedCount);

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The controller stays closed with the same spec, but the change is forwarded
    EXPECT_FALSE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
    EXPECT_EQ(availableOutputDevicesChangedCount, 1);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_RetriesWithLastValidSpec_AfterFailedReopen)
{
    //! [GIVEN] The headphones are opened on the default driver
    givenCurrentDriverIsDefault();
    givenOpened(HEADPHONES);

    //! [GIVEN] The driver can't open any device, and blanks its spec after a failed open
    EXPECT_CALL(*m_defaultDriver->mock, open(_, _))
    .Times(2)
    .WillRepeatedly(DoAll(Assign(&m_defaultDriver->activeSpec, IAudioDriver::Spec()), Return(false)))
    .RetiresOnSaturation();

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_defaultDriver);

    //! [THEN] The driver is closed with a blank spec
    EXPECT_FALSE(m_controller->isOpened());
    EXPECT_FALSE(m_controller->activeSpec().isValid());

    //! [THEN] The headphones are reopened with the last valid spec
    EXPECT_CALL(*m_defaultDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [WHEN] The device list changes again
    notifyDevicesChanged(*m_defaultDriver);

    //! [THEN] The headphones are the active device
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
    EXPECT_EQ(m_controller->outputDevice(), HEADPHONES);
}

TEST_F(Audio_AudioDriverControllerTests, ChangeBufferSize_ReopensDriverWithNewBufferSize)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    constexpr samples_t BUFFER_SIZE = 256;
    OutputSpec expectedOutput = DESIRED_OUTPUT_SPEC;
    expectedOutput.samplesPerChannel = BUFFER_SIZE;

    //! [THEN] The driver is reopened with the new buffer size
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));

    //! [THEN] The buffer size is saved and sent to the engine
    EXPECT_CALL(*m_configuration, setDriverBufferSize(BUFFER_SIZE));
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(expectedOutput), _))
    .Times(AtLeast(1));

    //! [WHEN] Changing the buffer size
    m_controller->changeBufferSize(BUFFER_SIZE);
    async::processMessages();

    //! [THEN] The driver is still opened
    EXPECT_TRUE(m_controller->isOpened());
}

TEST_F(Audio_AudioDriverControllerTests, ChangeBufferSize_RestoresPreviousSpec_WhenReopenFails)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    constexpr samples_t BUFFER_SIZE = 256;
    OutputSpec expectedOutput = DESIRED_OUTPUT_SPEC;
    expectedOutput.samplesPerChannel = BUFFER_SIZE;

    //! [GIVEN] The headphones can't be reopened with the new buffer size
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] The new buffer size is tried, then the previous spec is restored
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The new buffer size isn't saved or sent to the engine
    EXPECT_CALL(*m_configuration, setDriverBufferSize(_))
    .Times(0);
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(expectedOutput), _))
    .Times(0);

    //! [THEN] The previous spec is sent to the engine again
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(DESIRED_OUTPUT_SPEC), _));

    //! [WHEN] Changing the buffer size
    m_controller->changeBufferSize(BUFFER_SIZE);
    async::processMessages();

    //! [THEN] The headphones are still opened with the previous spec
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
}

TEST_F(Audio_AudioDriverControllerTests, ChangeBufferSize_OnlySaves_WhenDriverIsClosed)
{
    //! [GIVEN] The headphones were opened, then the controller was closed
    givenOpened(HEADPHONES);
    m_controller->close();

    constexpr samples_t BUFFER_SIZE = 256;

    //! [THEN] The buffer size is saved without reopening the driver
    EXPECT_CALL(*m_currentDriver->mock, open(_, _))
    .Times(0);
    EXPECT_CALL(*m_configuration, setDriverBufferSize(BUFFER_SIZE));

    //! [WHEN] Changing the buffer size
    m_controller->changeBufferSize(BUFFER_SIZE);
    async::processMessages();

    //! [THEN] The controller stays closed
    EXPECT_FALSE(m_controller->isOpened());
}

TEST_F(Audio_AudioDriverControllerTests, ChangeSampleRate_ReopensDriverWithNewSampleRate)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    constexpr sample_rate_t SAMPLE_RATE = 96000;
    OutputSpec expectedOutput = DESIRED_OUTPUT_SPEC;
    expectedOutput.sampleRate = SAMPLE_RATE;

    //! [THEN] The driver is reopened with the new sample rate
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));

    //! [THEN] The sample rate is saved and sent to the engine
    EXPECT_CALL(*m_configuration, setSampleRate(SAMPLE_RATE));
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(expectedOutput), _))
    .Times(AtLeast(1));

    //! [WHEN] Changing the sample rate
    m_controller->changeSampleRate(SAMPLE_RATE);
    async::processMessages();

    //! [THEN] The driver is still opened
    EXPECT_TRUE(m_controller->isOpened());
}

TEST_F(Audio_AudioDriverControllerTests, ChangeSampleRate_RestoresPreviousSpec_WhenReopenFails)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    constexpr sample_rate_t SAMPLE_RATE = 96000;
    OutputSpec expectedOutput = DESIRED_OUTPUT_SPEC;
    expectedOutput.sampleRate = SAMPLE_RATE;

    //! [GIVEN] The headphones can't be reopened with the new sample rate
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] The new sample rate is tried, then the previous spec is restored
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [THEN] The new sample rate isn't saved or sent to the engine
    EXPECT_CALL(*m_configuration, setSampleRate(_))
    .Times(0);
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(expectedOutput), _))
    .Times(0);

    //! [THEN] The previous spec is sent to the engine again
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(DESIRED_OUTPUT_SPEC), _));

    //! [WHEN] Changing the sample rate
    m_controller->changeSampleRate(SAMPLE_RATE);
    async::processMessages();

    //! [THEN] The headphones are still opened with the previous spec
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC));
}

TEST_F(Audio_AudioDriverControllerTests, ChangeSampleRate_OnlySaves_WhenDriverIsClosed)
{
    //! [GIVEN] The headphones were opened, then the controller was closed
    givenOpened(HEADPHONES);
    m_controller->close();

    constexpr sample_rate_t SAMPLE_RATE = 96000;

    //! [THEN] The sample rate is saved without reopening the driver
    EXPECT_CALL(*m_currentDriver->mock, open(_, _))
    .Times(0);
    EXPECT_CALL(*m_configuration, setSampleRate(SAMPLE_RATE));

    //! [WHEN] Changing the sample rate
    m_controller->changeSampleRate(SAMPLE_RATE);
    async::processMessages();

    //! [THEN] The controller stays closed
    EXPECT_FALSE(m_controller->isOpened());
}

//! FontDaw (FD-230): a missing device falls back to the system default, and the user's choice is kept

TEST_F(Audio_AudioDriverControllerTests, Open_FallsBackToSystemDefault_AndKeepsSavedDevice_WhenSavedDeviceIsMissing)
{
    //! [GIVEN] The headphones were chosen, but they are not connected
    givenSavedDevice(HEADPHONES);
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" }, { SPEAKERS, "Speakers" } });
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [GIVEN] The driver names a concrete device as its default (as WASAPI does)
    ON_CALL(*m_currentDriver->mock, defaultDevice())
    .WillByDefault(Return(SPEAKERS));

    //! [THEN] The headphones are tried, then the "System default" entry is opened, not the driver's
    //! concrete default device
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _))
    .Times(0);

    //! [THEN] The headphones stay the saved device
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(_))
    .Times(0);

    //! [WHEN] Opening the headphones
    bool ok = m_controller->open(makeSpec(HEADPHONES), nullptr);
    async::processMessages();

    //! [THEN] The system default is the active device
    EXPECT_TRUE(ok);
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
}

TEST_F(Audio_AudioDriverControllerTests, Open_FallsBackToDriverDefaultDevice_WhenThereIsNoSystemDefaultEntry)
{
    //! [GIVEN] A driver without a "System default" entry (as ASIO), and the headphones can't be opened
    givenDevices(*m_currentDriver, { { SPEAKERS, "Speakers" } });
    ON_CALL(*m_currentDriver->mock, defaultDevice())
    .WillByDefault(Return(SPEAKERS));
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [THEN] The headphones are tried, then the driver's default device is opened
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, DESIRED_OUTPUT_SPEC), _));

    //! [WHEN] Opening the headphones
    bool ok = m_controller->open(makeSpec(HEADPHONES), nullptr);
    async::processMessages();

    //! [THEN] The speakers are the active device
    EXPECT_TRUE(ok);
    EXPECT_EQ(m_controller->outputDevice(), SPEAKERS);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_KeepsSavedDevice_WhenActiveDeviceIsGone)
{
    //! [GIVEN] The headphones were chosen and are opened
    givenSavedDevice(HEADPHONES);
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" }, { HEADPHONES, "Headphones" } });
    givenOpened(HEADPHONES);

    //! [GIVEN] The headphones are unplugged
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" } });
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _))
    .WillByDefault(Return(false));

    //! [THEN] The headphones are tried, then the system default is opened, and the headphones stay
    //! the saved device
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(_))
    .Times(0);

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The system default is the active device
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_ReturnsToSavedDevice_WhenItIsAvailableAgain)
{
    //! [GIVEN] The headphones were chosen, but the system default is open because they were missing
    givenSavedDevice(HEADPHONES);
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" } });
    givenOpened(DEFAULT_DEVICE_ID);

    //! [GIVEN] The headphones are plugged in again
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" }, { HEADPHONES, "Headphones" } });

    //! [THEN] The headphones are opened
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _));

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The headphones are the active device
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), HEADPHONES);
}

TEST_F(Audio_AudioDriverControllerTests, DeviceListChange_StaysOnSystemDefault_WhileSavedDeviceIsMissing)
{
    //! [GIVEN] The headphones were chosen, but the system default is open because they are missing
    givenSavedDevice(HEADPHONES);
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" } });
    givenOpened(DEFAULT_DEVICE_ID);

    //! [THEN] The system default is reopened, the headphones aren't tried
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DESIRED_OUTPUT_SPEC), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, DESIRED_OUTPUT_SPEC), _))
    .Times(0);

    //! [WHEN] The device list changes (another device, or the OS default changed)
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The system default is the active device
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
}

TEST_F(Audio_AudioDriverControllerTests, SelectOutputDevice_SavesSystemDefault_WhenUserChoosesIt)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [THEN] The system default is saved, as the user's choice
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(AudioDeviceID(DEFAULT_DEVICE_ID)));

    //! [WHEN] Selecting the system default
    bool ok = m_controller->selectOutputDevice(DEFAULT_DEVICE_ID);
    async::processMessages();

    //! [THEN] The system default is the active device
    EXPECT_TRUE(ok);
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
}

//! FontDaw (FD-282): buffer size override
namespace {
constexpr samples_t OVERRIDE_SIZE = 128;
constexpr samples_t SAVED_SIZE = 256;

OutputSpec withBufferSize(OutputSpec output, samples_t samples)
{
    output.samplesPerChannel = samples;
    return output;
}
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_ReopensWithOverride_AndDoesNotSave)
{
    //! [GIVEN] The saved buffer size is 256 and the headphones are opened
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);

    const OutputSpec expectedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);

    //! [THEN] The driver is reopened with the override, which is sent to the engine and not saved
    EXPECT_CALL(*m_currentDriver->mock, close());
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));
    EXPECT_CALL(*m_configuration, setDriverBufferSize(_))
    .Times(0);
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(expectedOutput), _))
    .Times(AtLeast(1));

    //! [WHEN] Setting the override
    bool ok = m_controller->setBufferSizeOverride(OVERRIDE_SIZE);
    async::processMessages();

    //! [THEN] The override is active
    EXPECT_TRUE(ok);
    ASSERT_TRUE(m_controller->bufferSizeOverride().has_value());
    EXPECT_EQ(*m_controller->bufferSizeOverride(), OVERRIDE_SIZE);
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, expectedOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_Clear_ReopensAtSavedSize_AndDoesNotSave)
{
    //! [GIVEN] The saved buffer size is 256 and an override is set
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);

    //! [THEN] The driver is reopened at the saved size, and nothing is saved
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));
    EXPECT_CALL(*m_configuration, setDriverBufferSize(_))
    .Times(0);
    EXPECT_CALL(*m_rpcChannel, send(SetOutputSpecRequest(savedOutput), _))
    .Times(AtLeast(1));

    //! [WHEN] Clearing the override
    bool ok = m_controller->setBufferSizeOverride(std::nullopt);
    async::processMessages();

    //! [THEN] The override is gone
    EXPECT_TRUE(ok);
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, savedOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_Refused_ReturnsFalse_RestoresPreviousSpec_AndKeepsPreviousOverride)
{
    //! [GIVEN] The headphones are opened with an override of 64
    constexpr samples_t PREVIOUS_SIZE = 64;
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(PREVIOUS_SIZE));
    async::processMessages();

    const OutputSpec previousOutput = withBufferSize(DESIRED_OUTPUT_SPEC, PREVIOUS_SIZE);
    const OutputSpec refusedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);

    //! [GIVEN] The headphones refuse 128
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, refusedOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] The previous spec is restored, nothing is saved
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, refusedOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, previousOutput), _));
    EXPECT_CALL(*m_configuration, setDriverBufferSize(_))
    .Times(0);

    //! [WHEN] Setting an override that is refused
    bool ok = m_controller->setBufferSizeOverride(OVERRIDE_SIZE);
    async::processMessages();

    //! [THEN] The call failed, the previous override and spec are kept
    EXPECT_FALSE(ok);
    ASSERT_TRUE(m_controller->bufferSizeOverride().has_value());
    EXPECT_EQ(*m_controller->bufferSizeOverride(), PREVIOUS_SIZE);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, previousOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_SameValue_DoesNotReopen)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [THEN] The driver is not opened again
    EXPECT_CALL(*m_currentDriver->mock, open(_, _))
    .Times(0);
    EXPECT_CALL(*m_currentDriver->mock, close())
    .Times(0);

    //! [WHEN] Setting the same override
    bool ok = m_controller->setBufferSizeOverride(OVERRIDE_SIZE);
    async::processMessages();

    //! [THEN] It succeeds
    EXPECT_TRUE(ok);
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_WhileClosed_IsStored_AndUsedByNextOpen)
{
    //! [GIVEN] The driver was never opened
    const OutputSpec expectedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);

    //! [WHEN] Setting the override
    bool ok = m_controller->setBufferSizeOverride(OVERRIDE_SIZE);

    //! [THEN] It is stored
    EXPECT_TRUE(ok);
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));

    //! [THEN] The next open uses it
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));
    EXPECT_CALL(*m_configuration, setDriverBufferSize(_))
    .Times(0);

    //! [WHEN] Opening the headphones with the desired spec
    IAudioDriver::Spec activeSpec;
    EXPECT_TRUE(m_controller->open(makeSpec(HEADPHONES), &activeSpec));
    async::processMessages();

    //! [THEN] The opened spec has the override
    EXPECT_THAT(activeSpec, SpecIs(HEADPHONES, expectedOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_SelectOutputDevice_OpensNewDeviceWithOverride)
{
    //! [GIVEN] The desired spec is configured, the headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(DESIRED_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    const OutputSpec expectedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);

    //! [THEN] The speakers are opened with the override and saved as the device
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, expectedOutput), _));
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(SPEAKERS));

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The override is kept
    EXPECT_TRUE(ok);
    EXPECT_EQ(m_controller->outputDevice(), SPEAKERS);
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_SelectOutputDevice_Refused_RetriesAtSavedSize_DropsOverride_AndNotifies)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(DESIRED_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);

    //! [GIVEN] The speakers refuse 128 but take 256
    ON_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, overrideOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] The speakers are tried at 128 (the headphones are restored after that), then at 256, and saved
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, overrideOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, savedOutput), _));
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(SPEAKERS));

    subscribeDrops();

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] The speakers are active at the saved size, the override is dropped and the app is told
    EXPECT_TRUE(ok);
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(SPEAKERS, savedOutput));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    async::processMessages();
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::Refused);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DeviceListChange_ReopensWithOverride)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [GIVEN] The driver reports the saved size as its active spec
    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    m_currentDriver->activeSpec.output = DESIRED_OUTPUT_SPEC;

    //! [THEN] The device is reopened with the override
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _));

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The override is kept
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, overrideOutput));
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DeviceListChange_Refused_RetriesWithoutOverride_DropsAndNotifies)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    m_currentDriver->activeSpec.output = DESIRED_OUTPUT_SPEC;

    //! [GIVEN] The headphones refuse 128 now
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] The same device is tried again at the saved size
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));

    subscribeDrops();

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The override is dropped and the app is told, with the reason
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, savedOutput));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    async::processMessages();
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::Refused);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DeviceListChange_LastResortDefaultSpec_NeverTakesOverride)
{
    //! [GIVEN] The default output spec is configured
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));

    //! [GIVEN] A driver that doesn't report its spec when opened, so there is no last valid spec
    ON_CALL(*m_currentDriver->mock, open(_, _))
    .WillByDefault(Invoke([d = m_currentDriver.get()](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
        d->opened = true;
        d->activeSpec = spec;
        if (activeSpec) {
            *activeSpec = spec;
        }
        return true;
    }));

    //! [GIVEN] An override is set, the headphones are opened, and the driver blanked its active spec
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    ASSERT_TRUE(m_controller->open(makeSpec(HEADPHONES), nullptr));
    async::processMessages();
    m_currentDriver->activeSpec = IAudioDriver::Spec();

    //! [THEN] The device is reopened with the default spec, without the override
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC), _));

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The default spec is used at 1024 samples
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC));
}

//! FontDaw (FD-282): the last resort default spec doesn't carry the override, so it is dropped and reported
TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DeviceListChange_LastResortDefaultSpec_DropsOverride)
{
    //! [GIVEN] The default output spec is configured
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));

    //! [GIVEN] A driver that doesn't report its spec when opened, so there is no last valid spec
    ON_CALL(*m_currentDriver->mock, open(_, _))
    .WillByDefault(Invoke([d = m_currentDriver.get()](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
        d->opened = true;
        d->activeSpec = spec;
        if (activeSpec) {
            *activeSpec = spec;
        }
        return true;
    }));

    //! [GIVEN] An override is set, the headphones are opened, and the driver blanked its active spec
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    ASSERT_TRUE(m_controller->open(makeSpec(HEADPHONES), nullptr));
    async::processMessages();
    m_currentDriver->activeSpec = IAudioDriver::Spec();

    subscribeDrops();

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The default spec is in effect, so no override is reported, and the app is told why
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    async::processMessages();
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::DeviceFallback);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_SwitchToDefaultDriver_DropsOverride)
{
    //! [GIVEN] The default driver and its output spec are configured
    ON_CALL(*m_configuration, defaultAudioDriverName())
    .WillByDefault(Return(DEFAULT_DRIVER_NAME));
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));

    //! [GIVEN] The headphones are opened with an override
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [GIVEN] The current driver can't open any device anymore
    ON_CALL(*m_currentDriver->mock, open(_, _))
    .WillByDefault(Return(false));

    //! [THEN] The default driver is opened at the default size, without the override
    EXPECT_CALL(*m_defaultDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC), _));

    subscribeDrops();

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The override is dropped and the app is told, with the reason
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    async::processMessages();
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::DeviceFallback);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_ChangeCurrentAudioDriver_DropsOverride)
{
    //! [GIVEN] The default output spec is configured, the headphones are opened with an override
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [GIVEN] Another driver is available
    const std::string NEW_DRIVER_NAME("DirectSound");
    DriverPtr newDriver = makeDriver(NEW_DRIVER_NAME);

    //! [THEN] The new driver is opened at the default size
    EXPECT_CALL(*newDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, DEFAULT_OUTPUT_SPEC), _));

    subscribeDrops();

    //! [WHEN] Switching to the new driver
    m_controller->changeCurrentAudioDriver(NEW_DRIVER_NAME);
    async::processMessages();

    //! [THEN] The override is dropped and the app is told, with the reason
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    async::processMessages();
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::DriverChanged);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_ChangeSampleRate_KeepsOverride)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    constexpr sample_rate_t SAMPLE_RATE = 44100;
    OutputSpec expectedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    expectedOutput.sampleRate = SAMPLE_RATE;

    //! [THEN] The driver is reopened with the new rate and the override
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, expectedOutput), _));
    EXPECT_CALL(*m_configuration, setSampleRate(SAMPLE_RATE));

    //! [WHEN] Changing the sample rate
    m_controller->changeSampleRate(SAMPLE_RATE);
    async::processMessages();

    //! [THEN] The override is kept
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, expectedOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_ClearWhileClosed_NextDeviceChangeReopensAtSavedSize)
{
    //! [GIVEN] The headphones are opened with an override; a later reopen fails at once and the restore
    //! fails too, so the driver is left closed with a blank spec (the last valid spec carries the override)
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    bool refuseAll = true;
    Driver* d = m_currentDriver.get();
    ON_CALL(*d->mock, open(_, _))
    .WillByDefault(Invoke([d, &refuseAll](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
        if (refuseAll) {
            return false;
        }
        d->opened = true;
        d->activeSpec = spec;
        if (activeSpec) {
            *activeSpec = spec;
        }
        d->activeSpecChanged.send(spec);
        return true;
    }));
    EXPECT_FALSE(m_controller->setBufferSizeOverride(64));
    givenClosedWithBlankSpec(*m_currentDriver);
    refuseAll = false;

    //! [WHEN] Clearing the override while the driver is closed
    EXPECT_TRUE(m_controller->setBufferSizeOverride(std::nullopt));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());

    //! [THEN] The next device-list change reopens at the saved size, not at the old override
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The driver runs at the saved size
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, savedOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DeviceListChange_Unplugged_ReportsDeviceFallback)
{
    //! [GIVEN] The headphones are opened with an override, and the default device exists
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" } });
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();
    m_currentDriver->activeSpec.output = DESIRED_OUTPUT_SPEC;

    //! [GIVEN] The headphones are gone: they refuse every open, at both sizes
    ON_CALL(*m_currentDriver->mock, open(testing::Field(&IAudioDriver::Spec::deviceId, HEADPHONES), _))
    .WillByDefault(Return(false));

    subscribeDrops();

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);
    async::processMessages();

    //! [THEN] The default device is used, and the drop is a device fallback, not a refusal
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_EQ(m_controller->outputDevice(), DEFAULT_DEVICE_ID);
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::DeviceFallback);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_SelectOutputDevice_RefusedAtBothSizes_ReturnsFalse_KeepsOverride)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);

    //! [GIVEN] The speakers refuse 128 and 256
    ON_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, overrideOutput), _))
    .WillByDefault(Return(false));
    ON_CALL(*m_currentDriver->mock, open(SpecIs(SPEAKERS, savedOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] Nothing is saved
    EXPECT_CALL(*m_configuration, setAudioOutputDeviceId(_))
    .Times(0);

    subscribeDrops();

    //! [WHEN] Selecting the speakers
    bool ok = m_controller->selectOutputDevice(SPEAKERS);
    async::processMessages();

    //! [THEN] It failed, the headphones are back, the override stays and nothing was reported
    EXPECT_FALSE(ok);
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, overrideOutput));
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));
    EXPECT_TRUE(m_drops.empty());
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_ChangeBufferSize_WithOverride_SavesWithoutReopen)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [THEN] The new size is saved once, and the driver is not touched
    EXPECT_CALL(*m_configuration, setDriverBufferSize(1024))
    .Times(1);
    EXPECT_CALL(*m_currentDriver->mock, open(_, _))
    .Times(0);
    EXPECT_CALL(*m_currentDriver->mock, close())
    .Times(0);

    //! [WHEN] Changing the buffer size
    m_controller->changeBufferSize(1024);
    async::processMessages();

    //! [THEN] The override still wins
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(OVERRIDE_SIZE));
    EXPECT_EQ(m_controller->activeSpec().output.samplesPerChannel, OVERRIDE_SIZE);
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_ZeroIsRefused)
{
    //! [GIVEN] The headphones are opened
    givenOpened(HEADPHONES);

    //! [THEN] The driver is not touched
    EXPECT_CALL(*m_currentDriver->mock, open(_, _))
    .Times(0);

    //! [WHEN] Setting an override of 0
    bool ok = m_controller->setBufferSizeOverride(0);

    //! [THEN] It is refused
    EXPECT_FALSE(ok);
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_Open_OverrideRefused_RetriesAtSavedSizeOnSameDevice)
{
    //! [GIVEN] An override is set before the first open, and the headphones refuse it
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));

    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _))
    .WillByDefault(Return(false));

    //! [THEN] The same device is tried at the saved size
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));

    subscribeDrops();

    //! [WHEN] Opening the headphones
    IAudioDriver::Spec activeSpec;
    bool ok = m_controller->open(makeSpec(HEADPHONES), &activeSpec);
    async::processMessages();

    //! [THEN] It is opened at the saved size and the drop is a refusal
    EXPECT_TRUE(ok);
    EXPECT_THAT(activeSpec, SpecIs(HEADPHONES, savedOutput));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    ASSERT_EQ(m_drops.size(), 1u);
    EXPECT_EQ(m_drops.front(), BufferSizeOverrideDropReason::Refused);
}

//! FontDaw (FD-282): a drop leaves the spec kept for a reopen with the override's size, so the next reopen
//! must use the saved size even when every open failed after the drop
TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DropThenEveryOpenFails_NextReopenUsesSavedSize)
{
    //! [GIVEN] No other driver to fall back to, and the headphones opened with an override
    ON_CALL(*m_configuration, defaultAudioDriverName())
    .WillByDefault(Return(CURRENT_DRIVER_NAME));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [GIVEN] Every open fails (and blanks the spec, as a real driver may)
    bool refuseAll = true;
    openOrRefuse(*m_currentDriver, refuseAll);

    //! [WHEN] The device list changes: the override and the saved size are refused, so are the default device
    //! and the (absent) fallback driver
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The override is dropped, and the driver is closed with the retry pending
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    EXPECT_FALSE(m_controller->isOpened());

    //! [GIVEN] The headphones accept again
    refuseAll = false;

    //! [THEN] The reopen is at the saved size, not at the dropped override's
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));

    //! [WHEN] The device list changes again
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The driver runs at the saved size
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, savedOutput));
}

//! FontDaw (FD-282): the same when the fallback goes to the default driver, which fails as well; the
//! controller then runs on the default driver, and its next reopen must use the saved size
TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DropThenDefaultDriverFails_NextReopenUsesSavedSize)
{
    //! [GIVEN] A default driver other than the current one (the fixture's), and the headphones opened with
    //! an override
    ON_CALL(*m_configuration, defaultAudioDriverName())
    .WillByDefault(Return(DEFAULT_DRIVER_NAME));
    ON_CALL(*m_configuration, defaultOutputSpec())
    .WillByDefault(Return(DEFAULT_OUTPUT_SPEC));
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    //! [GIVEN] Every open of both drivers fails
    bool refuseAll = true;
    openOrRefuse(*m_currentDriver, refuseAll);
    openOrRefuse(*m_defaultDriver, refuseAll);

    //! [WHEN] The device list changes: the override and the saved size are refused, so are the default
    //! device and the default driver
    notifyDevicesChanged(*m_currentDriver);

    //! [THEN] The override is dropped, and the driver is closed with the retry pending
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    EXPECT_FALSE(m_controller->isOpened());

    //! [GIVEN] The default driver accepts again
    refuseAll = false;

    //! [THEN] The reopen, on the default driver (the controller's driver after the failed switch), is on
    //! the last valid device at the saved size, not at the dropped override's
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    EXPECT_CALL(*m_defaultDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));

    //! [WHEN] The device list of the default driver changes
    notifyDevicesChanged(*m_defaultDriver);

    //! [THEN] The driver runs at the saved size
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, savedOutput));
}

//! FontDaw (FD-282): a driver change whose open fails keeps the pending restore of the saved size
TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DriverChangeOpenFails_KeepsRestoreFlag)
{
    //! [GIVEN] The headphones are opened with an override; a later reopen fails at once and the restore
    //! fails too, so the driver is left closed with a blank spec (the last valid spec carries the override)
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    bool refuseAll = true;
    auto openOrRefuse = [&refuseAll](Driver* d) {
        return [d, &refuseAll](const IAudioDriver::Spec& spec, IAudioDriver::Spec* activeSpec) {
            if (refuseAll) {
                return false;
            }
            d->opened = true;
            d->activeSpec = spec;
            if (activeSpec) {
                *activeSpec = spec;
            }
            d->activeSpecChanged.send(spec);
            return true;
        };
    };
    ON_CALL(*m_currentDriver->mock, open(_, _))
    .WillByDefault(Invoke(openOrRefuse(m_currentDriver.get())));
    ON_CALL(*m_defaultDriver->mock, open(_, _))
    .WillByDefault(Invoke(openOrRefuse(m_defaultDriver.get())));
    EXPECT_FALSE(m_controller->setBufferSizeOverride(64));
    givenClosedWithBlankSpec(*m_currentDriver);

    //! [GIVEN] The override is cleared while the driver is closed (a restore of the saved size is pending)
    EXPECT_TRUE(m_controller->setBufferSizeOverride(std::nullopt));

    //! [WHEN] Changing to another driver, whose open fails
    m_controller->changeCurrentAudioDriver(DEFAULT_DRIVER_NAME);
    async::processMessages();
    EXPECT_FALSE(m_controller->isOpened());

    //! [GIVEN] The new driver can open now
    refuseAll = false;

    //! [THEN] The reopen is at the saved size: the spec kept for it still carries the old override's size
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    EXPECT_CALL(*m_defaultDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));

    //! [WHEN] The device list of the new driver changes
    notifyDevicesChanged(*m_defaultDriver);

    //! [THEN] The driver runs at the saved size
    EXPECT_TRUE(m_controller->isOpened());
    EXPECT_THAT(m_controller->activeSpec(), SpecIs(HEADPHONES, savedOutput));
}

TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DropIsDeliveredAfterTheReopen)
{
    //! [GIVEN] The headphones are chosen and opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenSavedDevice(HEADPHONES);
    givenDevices(*m_currentDriver, { { DEFAULT_DEVICE_ID, "System default" }, { HEADPHONES, "Headphones" } });
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();
    m_currentDriver->activeSpec.output = DESIRED_OUTPUT_SPEC;

    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);

    //! [GIVEN] The headphones refuse both the override and the saved size, so the retry fails too
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _))
    .WillOnce(Return(false));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _))
    .WillOnce(Return(false));

    //! [GIVEN] The system default device opens at the saved size
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(DEFAULT_DEVICE_ID, savedOutput), _));

    //! [GIVEN] A receiver that reads the controller's state when the reason arrives
    bool receivedOpened = false;
    IAudioDriver::Spec receivedSpec;
    std::vector<BufferSizeOverrideDropReason> reasons;
    m_controller->bufferSizeOverrideDropped().onReceive(this, [&](BufferSizeOverrideDropReason reason) {
        reasons.push_back(reason);
        receivedOpened = m_controller->isOpened();
        receivedSpec = m_controller->activeSpec();
    });

    //! [WHEN] The device list changes
    notifyDevicesChanged(*m_currentDriver);
    async::processMessages();

    //! [THEN] The fallback device was open when the reason arrived (delivered synchronously, the
    //! driver would still have been closed)
    ASSERT_EQ(reasons.size(), 1u);
    EXPECT_EQ(reasons.front(), BufferSizeOverrideDropReason::DeviceFallback);
    EXPECT_TRUE(receivedOpened);
    EXPECT_EQ(receivedSpec.deviceId, AudioDeviceID(DEFAULT_DEVICE_ID));
}

//! FontDaw (FD-282): a reason queued by a drop is not delivered when a newer override was set before it arrived
TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_StaleDropIsNotDelivered)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();

    const samples_t newSize = 64;
    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    const OutputSpec savedOutput = withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE);
    const OutputSpec newOutput = withBufferSize(DESIRED_OUTPUT_SPEC, newSize);
    m_currentDriver->activeSpec.output = DESIRED_OUTPUT_SPEC;

    //! [GIVEN] The headphones refuse the override now, but take the saved size and the new one
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _))
    .WillByDefault(Return(false));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, savedOutput), _));
    EXPECT_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, newOutput), _));

    subscribeDrops();

    //! [WHEN] The device list changes: the first processMessages runs the handler, which drops the
    //! override and queues the reason (a further message, delivered by the next processMessages)
    m_currentDriver->availableOutputDevicesChanged.notify();
    async::processMessages();

    //! [WHEN] A newer override is set before the queued reason arrives
    ASSERT_TRUE(m_controller->setBufferSizeOverride(newSize));
    async::processMessages();

    //! [THEN] The stale reason is not delivered, and the newer override stays
    EXPECT_TRUE(m_drops.empty());
    EXPECT_EQ(m_controller->bufferSizeOverride(), std::optional<samples_t>(newSize));
}

//! FontDaw (FD-282): a queued drop is not delivered when the override was set and cleared again before it
//! arrived. At delivery time has_value() is false, as for a real drop: only the generation tells them apart
TEST_F(Audio_AudioDriverControllerTests, BufferSizeOverride_DropThenSetAndClear_DeliversNothing)
{
    //! [GIVEN] The headphones are opened with an override
    ON_CALL(*m_configuration, desiredOutputSpec())
    .WillByDefault(Return(withBufferSize(DESIRED_OUTPUT_SPEC, SAVED_SIZE)));
    givenOpened(HEADPHONES);
    ASSERT_TRUE(m_controller->setBufferSizeOverride(OVERRIDE_SIZE));
    async::processMessages();
    m_currentDriver->activeSpec.output = DESIRED_OUTPUT_SPEC;

    //! [GIVEN] The headphones refuse the override now, but take any other size
    const OutputSpec overrideOutput = withBufferSize(DESIRED_OUTPUT_SPEC, OVERRIDE_SIZE);
    ON_CALL(*m_currentDriver->mock, open(SpecIs(HEADPHONES, overrideOutput), _))
    .WillByDefault(Return(false));

    subscribeDrops();

    //! [WHEN] The device list changes: the override is dropped and the reason queued
    m_currentDriver->availableOutputDevicesChanged.notify();
    async::processMessages();
    ASSERT_FALSE(m_controller->bufferSizeOverride().has_value());

    //! [WHEN] A new override is set and cleared again before the queued reason arrives
    ASSERT_TRUE(m_controller->setBufferSizeOverride(64));
    ASSERT_TRUE(m_controller->setBufferSizeOverride(std::nullopt));
    EXPECT_FALSE(m_controller->bufferSizeOverride().has_value());
    async::processMessages();

    //! [THEN] The stale reason is not delivered
    EXPECT_TRUE(m_drops.empty());
}
}
