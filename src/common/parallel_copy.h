// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 2, road "new textures each time"): splits one large copy over a few
// helper threads and the calling thread, and returns when all of it is done. The bytes are the
// same as one copy by the caller; only the time on the calling thread changes.

#include <cstdint>
#include <functional>

namespace Common::ParallelCopy {

/// Calls part(begin, end) for pieces of [0, size) that together cover it exactly once. Pieces
/// start at multiples of `align` (except the first at 0). With fewer than two pieces, or when the
/// helpers are busy with another caller, everything runs on the calling thread.
void Run(uint64_t size, uint64_t align, const std::function<void(uint64_t, uint64_t)>& part);

/// Helper threads in use (0 until the first call). For logs and tests.
unsigned Helpers();

} // namespace Common::ParallelCopy
