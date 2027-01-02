// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 4a): NHLPORT_GPU_THREAD_PRIORITY=1 gives the drawing thread
// (shadPS4:GpuCommandProcessor) above-normal priority and asks Windows to run it at full speed
// (power throttling off, which Windows documents as high QoS; on processors with fast and slow
// cores it prefers the fast ones). Above normal stays below the present thread (highest) and the
// sound threads (SDL plays at time-critical). Off: normal priority and no request, as in 1.1.8.
// The thread checks the switch when it wakes, so an A/B test can change it while the game runs.

namespace AmdGpu {

class PriorityLatch {
public:
    /// True when the state must be applied now (first call, or the wanted state changed).
    bool Changed(bool want) {
        const bool changed = !applied_ || want != state_;
        applied_ = true;
        state_ = want;
        return changed;
    }

private:
    bool applied_ = false;
    bool state_ = false;
};

/// Applies the wanted state to the calling thread. Returns false if Windows refused a part.
bool ApplyGpuThreadPriority(bool high);

} // namespace AmdGpu
