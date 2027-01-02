// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef _WIN32
#include <windows.h>
#endif

#include <chrono>
#include <thread>
#include <vector>
#include <fmt/format.h>
#include "common/thread_probe.h"

namespace Diag {

#ifdef _WIN32
namespace {

std::string ModuleOf(uintptr_t addr) {
    if (addr == 0) {
        return "?";
    }
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(addr), &module) ||
        !module) {
        return fmt::format("{:#x} (no module: generated code or a heap)", addr);
    }
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(module, path, MAX_PATH);
    std::wstring w{path, n};
    const auto slash = w.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        w = w.substr(slash + 1);
    }
    std::string name;
    for (wchar_t c : w) {
        name += c < 128 ? static_cast<char>(c) : '?';
    }
    return fmt::format("{}+{:#x}", name, addr - reinterpret_cast<uintptr_t>(module));
}

} // namespace

std::string DescribeThread(uint32_t tid, int samples, int gap_ms) {
    if (tid == GetCurrentThreadId()) {
        return "the watchman's own thread";
    }
    const HANDLE h = OpenThread(THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME |
                                    THREAD_GET_CONTEXT,
                                FALSE, tid);
    if (!h) {
        return fmt::format("cannot open thread {} (error {})", tid, GetLastError());
    }
    uintptr_t start = 0;
    using NtQit = LONG(WINAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
    static const auto nt_query = reinterpret_cast<NtQit>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    if (nt_query) {
        constexpr int ThreadQuerySetWin32StartAddress = 9;
        nt_query(h, ThreadQuerySetWin32StartAddress, &start, sizeof(start), nullptr);
    }
    std::vector<uintptr_t> ips;
    ips.reserve(samples);
    for (int i = 0; i < samples; ++i) {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        // Only these three calls happen while the thread is stopped: no allocation, no lock of ours.
        if (SuspendThread(h) != DWORD(-1)) {
            const BOOL ok = GetThreadContext(h, &ctx);
            ResumeThread(h);
            if (ok) {
#if defined(_M_X64) || defined(__x86_64__)
                ips.push_back(static_cast<uintptr_t>(ctx.Rip));
#elif defined(_M_ARM64) || defined(__aarch64__)
                ips.push_back(static_cast<uintptr_t>(ctx.Pc));
#endif
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(gap_ms));
    }
    CloseHandle(h);
    std::string out = fmt::format("start {:#x} ({}), samples", start, ModuleOf(start));
    for (const auto ip : ips) {
        out += " " + ModuleOf(ip);
    }
    if (ips.empty()) {
        out += " none";
    }
    return out;
}

#else

std::string DescribeThread(uint32_t tid, int samples, int gap_ms) {
    (void)samples;
    (void)gap_ms;
    return fmt::format("thread {}: start address and samples are read on Windows only", tid);
}

#endif

} // namespace Diag
