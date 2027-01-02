// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 4a): NHLPORT_SKIP_SAME_STATE=1 skips bindPipeline and
// setVertexInputEXT in a draw when the previous draw on the same command buffer already set
// exactly that, and nothing else bound a pipeline in between. Anything else that binds a pipeline
// on the draw command buffer (blits, host passes, compute, the xfb capture) calls Forget(), and a
// new command buffer has a new submit tick, so the next draw binds again as in 1.1.8.

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace Vulkan {

/// Raised by every pipeline bind outside Rasterizer::Draw on the scheduler's command buffer.
inline std::atomic<uint64_t> foreign_bind_epoch{0};
inline void ForgetBoundState() {
    foreign_bind_epoch.fetch_add(1, std::memory_order_relaxed);
}

class SameStateFilter {
public:
    /// True when the pipeline must be bound. tick: the scheduler's current submit tick.
    bool NeedPipeline(bool enabled, uint64_t tick, uint64_t pipeline) {
        Sync(tick);
        const bool need = !enabled || !have_pipeline_ || pipeline_ != pipeline;
        pipeline_ = pipeline;
        have_pipeline_ = true;
        return need;
    }
    /// True when the vertex input must be set: a = the bindings, b = the attributes, as bytes.
    bool NeedVertexInput(bool enabled, uint64_t tick, const void* a, size_t na,
                         const void* b = nullptr, size_t nb = 0) {
        Sync(tick);
        scratch_.clear();
        if (na) {
            scratch_.insert(scratch_.end(), static_cast<const uint8_t*>(a),
                            static_cast<const uint8_t*>(a) + na);
        }
        scratch_.push_back(0xa5); // keeps "bindings A, attributes B" apart from other splits
        if (nb) {
            scratch_.insert(scratch_.end(), static_cast<const uint8_t*>(b),
                            static_cast<const uint8_t*>(b) + nb);
        }
        const bool same = have_input_ && scratch_ == input_;
        input_.swap(scratch_);
        have_input_ = true;
        return !enabled || !same;
    }
    /// Counted skips, for the log.
    uint64_t skipped_pipelines = 0, skipped_inputs = 0;

private:
    void Sync(uint64_t tick) {
        const uint64_t epoch = foreign_bind_epoch.load(std::memory_order_relaxed);
        if (tick != tick_ || epoch != epoch_) {
            tick_ = tick;
            epoch_ = epoch;
            have_pipeline_ = have_input_ = false;
        }
    }
    uint64_t tick_ = ~0ull, epoch_ = ~0ull, pipeline_ = 0;
    bool have_pipeline_ = false, have_input_ = false;
    std::vector<uint8_t> input_, scratch_;
};

} // namespace Vulkan
