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

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <thread>

#include "async/async.h"
#include "async/asyncable.h"
#include "async/notification.h"
#include "async/processevents.h"

using namespace muse;

class Global_Async_QueuePoolTests : public ::testing::Test, public async::Asyncable
{
};

//! FontDaw (FD-336 hal-deadlock): the record of the second half of the deadlock.
//! QueuePool::processMessages holds the thread's mutex while it runs the ports, and the first send from another
//! thread to this one registers a port under the same mutex. So a message that waits for that thread never ends.
//! DISABLED: fails until the larger fix, processMessages running the ports without holding the mutex
//! (F11 in FontDaw's FRAMEWORK_CHANGES.md). Enable it with that fix.
//! The wait has a timeout, so the test fails rather than hangs when it is run.
TEST_F(Global_Async_QueuePoolTests, DISABLED_SendFromOtherThreadWhilePortIsRunning)
{
    //! GIVEN A notification with a receiver in this thread
    async::Notification changed;
    int receivedCount = 0;
    changed.onNotify(this, [&receivedCount]() { ++receivedCount; });

    //! GIVEN A message of this thread that waits until another thread has sent the notification
    std::thread sender;
    std::promise<void> sent;
    bool sentWhileRunning = false;

    async::Async::call(this, [&]() {
        sender = std::thread([&]() {
            changed.notify();
            sent.set_value();
        });

        sentWhileRunning = sent.get_future().wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    });

    //! WHEN The message is processed
    async::processMessages();
    ASSERT_TRUE(sender.joinable());
    sender.join();

    //! THEN The other thread did not have to wait for the end of the message
    EXPECT_TRUE(sentWhileRunning);

    //! THEN The notification is received
    async::processMessages();
    EXPECT_EQ(receivedCount, 1);
}
