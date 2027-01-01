// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstdint>

// Draws per shown frame. The running count starts again at 0 when a frame is shown, so it says
// nothing right after that: the next frame is often in the queue already, with all its draws in
// the count that was just closed. Decisions about a frame use the last closed count.
class FrameDrawCounter {
public:
    void Add() noexcept {
        m_running.fetch_add(1, std::memory_order_relaxed);
    }

    // A frame is shown: closes its count and returns it.
    int32_t EndFrame() noexcept {
        const int32_t draws = m_running.exchange(0, std::memory_order_relaxed);
        m_last.store(draws, std::memory_order_relaxed);
        return draws;
    }

    [[nodiscard]] uint32_t LastFrame() const noexcept {
        const int32_t draws = m_last.load(std::memory_order_relaxed);
        return draws > 0 ? static_cast<uint32_t>(draws) : 0u;
    }

private:
    std::atomic_int32_t m_running = 0;
    std::atomic_int32_t m_last = 0;
};
