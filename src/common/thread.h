// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include "common/types.h"

namespace Common {

enum class ThreadPriority : u32 {
    Low = 0,
    Normal = 1,
    High = 2,
    VeryHigh = 3,
    Critical = 4,
};

void SetCurrentThreadRealtime(std::chrono::nanoseconds period_ns);

void SetCurrentThreadPriority(ThreadPriority new_priority);

void SetCurrentThreadName(const char* name);

void SetThreadName(void* thread, const char* name);

bool AccurateSleep(std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   bool interruptible);

/// Process-wide timer setup: on Windows a 1 ms timer resolution that Windows 11 keeps.
void ConfigureProcessTimers();

class AccurateTimer {
    std::chrono::nanoseconds target_interval{};
    std::chrono::nanoseconds total_wait{};
    std::chrono::nanoseconds spin_tail{};

    std::chrono::high_resolution_clock::time_point start_time;

public:
    /// spin_tail: the last part of each wait is spent spinning instead of sleeping.
    explicit AccurateTimer(std::chrono::nanoseconds target_interval,
                           std::chrono::nanoseconds spin_tail = {});

    void Start();

    void End();

    /// Forgets whole intervals of lateness instead of making them up with back-to-back ticks;
    /// returns how many intervals were dropped.
    u64 DropBacklog();

    /// Counts time spent outside Start() (e.g. waiting for other work) against the next wait.
    void Spend(std::chrono::nanoseconds time) {
        total_wait -= time;
    }

    std::chrono::nanoseconds GetTotalWait() const {
        return total_wait;
    }
};

std::string GetCurrentThreadName();

} // namespace Common
