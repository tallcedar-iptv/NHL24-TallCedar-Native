// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 4b, NHLPORT_TC_MEMO_REGION): a counter per 2 MB of guest memory,
// hashed into kBuckets, raised when an image there is registered or unregistered. FindImage's
// exact-match memo entry then stays valid while nothing changed in its own region, not only
// until any image anywhere changes. Safe from any thread: the counters are atomic. A hash
// collision only makes an entry stale early.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace VideoCore {

class RegionGenerations {
public:
    static constexpr uint32_t kBuckets = 4096;
    static constexpr uint32_t kBits = 21; // 2 MB

    void Bump(uint64_t addr, uint64_t size) {
        ForEach(addr, size, [](std::atomic<uint32_t>& c) { c.fetch_add(1, std::memory_order_acq_rel); });
    }
    /// Changes whenever Bump touched any part of [addr, addr + size). 0 only if nothing ever did.
    uint64_t Stamp(uint64_t addr, uint64_t size) {
        uint64_t sum = 0;
        ForEach(addr, size, [&](std::atomic<uint32_t>& c) { sum += c.load(std::memory_order_acquire); });
        return sum;
    }

private:
    template <typename F>
    void ForEach(uint64_t addr, uint64_t size, F&& f) {
        const uint64_t last = (addr + std::max<uint64_t>(size, 1) - 1) >> kBits;
        for (uint64_t g = addr >> kBits; g <= last; ++g) {
            f(counters_[(g * 2654435761ull) % kBuckets]);
        }
    }
    std::array<std::atomic<uint32_t>, kBuckets> counters_{};
};

} // namespace VideoCore
