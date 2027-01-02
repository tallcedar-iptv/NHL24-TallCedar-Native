// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 3): the watchman. A thread that uses more than kPercent of a core for
// kSeconds in a row gets one entry in nhl24_diag.log (name, start address, module, and a few
// samples of where it runs; the sampling is in diag_log.cpp). This class only decides when: once
// per thread, nothing for a busy thread that drops below the mark now and then.
// Off with NHLPORT_SPIN_WATCH=0; otherwise on whenever the diagnostic log samples threads.

#include <cstdint>
#include <unordered_map>

namespace Diag {

class SpinWatch {
public:
    static constexpr double kPercent = 90.0;
    static constexpr double kSeconds = 30.0;

    /// One sample of a thread: its CPU use over the last interval_s seconds. True exactly once per
    /// thread id, when it has stayed above kPercent for kSeconds.
    bool Update(uint32_t tid, double percent, double interval_s) {
        auto& st = threads_[tid];
        if (st.reported) {
            return false;
        }
        if (percent > kPercent && interval_s > 0) {
            st.above_s += interval_s;
        } else {
            st.above_s = 0;
        }
        if (st.above_s >= kSeconds) {
            st.reported = true;
            return true;
        }
        return false;
    }

    /// The thread ended; its id may come back for a new thread.
    void Forget(uint32_t tid) {
        threads_.erase(tid);
    }

private:
    struct State {
        double above_s = 0;
        bool reported = false;
    };
    std::unordered_map<uint32_t, State> threads_;
};

} // namespace Diag
