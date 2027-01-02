// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 3): where another thread of this process starts and runs, for the
// watchman's one entry. Windows: start address and module (NtQueryInformationThread), and a few
// instruction pointers taken by suspending the thread for a moment (nothing is allocated or logged
// while it is suspended). Elsewhere it says that it cannot look.

#include <cstdint>
#include <string>

namespace Diag {

/// One line: "start <addr> (<module>+<offset>), samples <module>+<offset> ...". samples: how many
/// instruction pointers to take, gap_ms apart.
std::string DescribeThread(uint32_t tid, int samples = 8, int gap_ms = 25);

} // namespace Diag
