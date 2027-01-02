// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef _WIN32
#include <windows.h>
#endif
#include "video_core/amdgpu/gpu_thread_priority.h"

namespace AmdGpu {

bool ApplyGpuThreadPriority(bool high) {
#ifdef _WIN32
    const HANDLE self = GetCurrentThread();
    bool ok = SetThreadPriority(self, high ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL) != 0;
    // Documented in "Quality of Service" (SetThreadInformation, ThreadPowerThrottling): control
    // mask with a cleared state bit turns throttling off (high QoS); both masks 0 give the
    // decision back to the system, which is what 1.1.8 has.
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = high ? THREAD_POWER_THROTTLING_EXECUTION_SPEED : 0;
    state.StateMask = 0;
    ok = SetThreadInformation(self, ThreadPowerThrottling, &state, sizeof(state)) != 0 && ok;
    return ok;
#else
    (void)high; // the owner plays on Windows; other systems keep their own scheduling
    return true;
#endif
}

} // namespace AmdGpu
