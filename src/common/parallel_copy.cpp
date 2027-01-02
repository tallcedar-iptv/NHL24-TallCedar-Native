// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "common/parallel_copy.h"
#include "common/thread.h"

namespace Common::ParallelCopy {

namespace {

constexpr uint64_t kMinPiece = 256u << 10; ///< smaller pieces cost more in wake-ups than they save

struct Pool {
    std::mutex call_mutex; ///< one caller at a time; others copy alone
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable done;
    const std::function<void(uint64_t, uint64_t)>* part = nullptr;
    uint64_t size = 0, piece = 0, pieces = 0;
    std::atomic<uint64_t> next{0};
    unsigned running = 0;
    bool open = false; ///< a call is handing out pieces; helpers join only while it is set
    uint64_t generation = 0;
    std::vector<std::thread> threads;

    explicit Pool(unsigned n) {
        for (unsigned i = 0; i < n; ++i) {
            threads.emplace_back([this, i] { Loop(i); });
            threads.back().detach();
        }
    }

    struct Job {
        const std::function<void(uint64_t, uint64_t)>* part;
        uint64_t size, piece, pieces;
    };

    void Work(const Job& job) {
        for (;;) {
            const uint64_t k = next.fetch_add(1, std::memory_order_relaxed);
            if (k >= job.pieces) {
                return;
            }
            const uint64_t begin = k * job.piece;
            const uint64_t end = std::min(job.size, begin + job.piece);
            (*job.part)(begin, end);
        }
    }

    void Loop(unsigned index) {
        Common::SetCurrentThreadName(("nhlport:Copy" + std::to_string(index)).c_str());
        uint64_t seen = 0;
        for (;;) {
            Job job;
            {
                std::unique_lock lk{mutex};
                wake.wait(lk, [&] { return generation != seen && open; });
                seen = generation;
                ++running;
                job = Job{part, size, piece, pieces};
            }
            Work(job);
            {
                std::scoped_lock lk{mutex};
                if (--running == 0) {
                    done.notify_all();
                }
            }
        }
    }
};

Pool* GetPool() {
    static Pool* pool = [] {
        const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
#ifdef PARALLEL_COPY_HELPERS // benchmarks only: a fixed number of helpers
        const unsigned n = PARALLEL_COPY_HELPERS;
        (void)hw;
#else
        const unsigned n = std::clamp(hw / 4, 1u, 3u);
#endif
        return new Pool(n); // lives for the whole process: the helpers are detached
    }();
    return pool;
}

} // namespace

void Run(uint64_t size, uint64_t align, const std::function<void(uint64_t, uint64_t)>& part) {
    if (align == 0) {
        align = 1;
    }
    if (size < 2 * kMinPiece) {
        part(0, size);
        return;
    }
    Pool* pool = GetPool();
    std::unique_lock call{pool->call_mutex, std::try_to_lock};
    if (!call.owns_lock()) {
        part(0, size);
        return;
    }
    const uint64_t workers = pool->threads.size() + 1;
    uint64_t piece = std::max(kMinPiece, (size + workers - 1) / workers);
    piece = (piece + align - 1) / align * align;
    {
        std::scoped_lock lk{pool->mutex};
        pool->part = &part;
        pool->size = size;
        pool->piece = piece;
        pool->pieces = (size + piece - 1) / piece;
        pool->next.store(0, std::memory_order_relaxed);
        pool->open = true;
        ++pool->generation;
    }
    pool->wake.notify_all();
    pool->Work(Pool::Job{&part, size, piece, (size + piece - 1) / piece});
    std::unique_lock lk{pool->mutex};
    // No piece is left: close the call, so a helper that wakes late does not join, and wait for
    // the helpers that are still inside a piece.
    pool->open = false;
    pool->done.wait(lk, [&] { return pool->running == 0; });
    pool->part = nullptr;
}

unsigned Helpers() {
    return static_cast<unsigned>(GetPool()->threads.size());
}

} // namespace Common::ParallelCopy
