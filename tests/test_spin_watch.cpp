// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>
#include "common/spin_watch.h"

using Diag::SpinWatch;

TEST(SpinWatch, SpinningThreadGivesOneEntry) {
    SpinWatch w;
    int entries = 0;
    for (int s = 0; s < 3600; ++s) { // an hour at 99%, one sample a second
        entries += w.Update(34104, 99.0, 1.0);
    }
    EXPECT_EQ(entries, 1);
}

TEST(SpinWatch, EntryComesAfter30Seconds) {
    SpinWatch w;
    for (int s = 0; s < 29; ++s) {
        EXPECT_FALSE(w.Update(1, 100.0, 1.0));
    }
    EXPECT_TRUE(w.Update(1, 100.0, 1.0));
}

TEST(SpinWatch, BusyButHonestThreadGivesNoFlood) {
    SpinWatch w;
    int entries = 0;
    // The drawing thread: 60-95% but never 30 s in a row above 90%.
    for (int s = 0; s < 10000; ++s) {
        const double pct = (s % 20 < 15) ? 95.0 : 60.0;
        entries += w.Update(7, pct, 1.0);
    }
    EXPECT_EQ(entries, 0);
}

TEST(SpinWatch, ReusedThreadIdIsWatchedAgain) {
    SpinWatch w;
    for (int s = 0; s < 30; ++s) {
        w.Update(9, 100.0, 1.0);
    }
    w.Forget(9);
    int entries = 0;
    for (int s = 0; s < 30; ++s) {
        entries += w.Update(9, 100.0, 1.0);
    }
    EXPECT_EQ(entries, 1);
}

TEST(SpinWatch, LongSampleIntervalsCount) {
    SpinWatch w;
    EXPECT_FALSE(w.Update(3, 99.0, 20.0));
    EXPECT_TRUE(w.Update(3, 99.0, 10.0));
}

#ifdef _WIN32
#include <atomic>
#include <thread>
#include <windows.h>
#include "common/thread_probe.h"

// Windows only (runs on the owner's PC, not on the Linux machine that wrote it): a thread that
// spins on purpose in this test program is named with this program as its module.
static std::atomic<bool> g_stop{false};
static void SpinHere() {
    while (!g_stop.load(std::memory_order_relaxed)) {
    }
}

TEST(ThreadProbe, SpinningTestThreadIsInThisProgram) {
    std::atomic<DWORD> tid{0};
    std::thread t([&] {
        tid = GetCurrentThreadId();
        SpinHere();
    });
    while (!tid) {
        std::this_thread::yield();
    }
    const std::string text = Diag::DescribeThread(tid, 8, 5);
    g_stop = true;
    t.join();
    EXPECT_NE(text.find("shadps4_smooth_test.exe+"), std::string::npos) << text;
}
#endif
