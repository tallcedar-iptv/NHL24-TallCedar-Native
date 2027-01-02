// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 2, road "the same textures return"): NHLPORT_TC_KEEP_RETURN=1 keeps
// the images that were used right after one of the last kReturns returns to play away from the
// garbage collector, as long as video memory stays below the collector's critical mark. Above that
// mark the collector works as in 1.1.8. It changes only which idle images the collector frees
// first; an image the game writes or unmaps is still invalidated or freed as before.

#include <cstdint>

namespace VideoCore::KeepPolicy {

/// How many of the last returns to play keep their images.
inline constexpr uint32_t kReturns = 3;
/// GPU frames after a return to play during which a used image is marked (about 4 s at 60 Hz).
inline constexpr uint64_t kMarkFrames = 240;

/// Mark to give an image used at gpu_frame, or 0 for none. return_epoch counts returns to play
/// (0 = none yet); return_frame is the GPU frame of the last one.
constexpr uint32_t MarkFor(uint32_t return_epoch, uint64_t return_frame, uint64_t gpu_frame) {
    if (return_epoch == 0 || gpu_frame < return_frame || gpu_frame - return_frame > kMarkFrames) {
        return 0;
    }
    return return_epoch;
}

/// True when the collector must leave this image alone.
constexpr bool Keep(bool enabled, uint32_t image_mark, uint32_t return_epoch, uint64_t memory_usage,
                    uint64_t critical_memory) {
    return enabled && image_mark != 0 && return_epoch >= image_mark &&
           return_epoch - image_mark < kReturns && memory_usage < critical_memory;
}

} // namespace VideoCore::KeepPolicy
