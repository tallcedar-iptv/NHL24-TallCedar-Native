// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "common/arch.h"
#include "common/assert.h"
#include "core/signals.h"
#include "emulator.h"

#if defined(ARCH_X86_64)
#define Crash() __asm__ __volatile__("int $3")
#elif defined(ARCH_ARM64)
#define Crash() __asm__ __volatile__("brk 0")
#else
#error "Missing Crash() implementation for target CPU architecture."
#endif

#ifdef _WIN32
// nhlport: Shutdown() can wait forever for a graphics card that stopped answering, and the game
// stayed on the screen instead of closing. End the process a few seconds later in any case.
// NHLPORT_CLOSE_AFTER_ERROR=0 turns it off.
static void EndProcessSoon() {
    static std::atomic<bool> started{false};
    const char* env = std::getenv("NHLPORT_CLOSE_AFTER_ERROR");
    if ((env && env[0] == '0') || started.exchange(true)) {
        return;
    }
    if (HANDLE thread = CreateThread(
            nullptr, 0,
            [](LPVOID) -> DWORD {
                Sleep(5000);
                TerminateProcess(GetCurrentProcess(), 0xDEAD);
                return 0;
            },
            nullptr, 0, nullptr)) {
        CloseHandle(thread);
    }
}
#else
static void EndProcessSoon() {}
#endif

void assert_fail_impl() {
    EndProcessSoon();
    Core::Signals::Instance()->RemoveHandlers();
    Common::Singleton<Core::Emulator>::Instance()->Shutdown();
    Crash();
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    assert_fail_impl();
}
