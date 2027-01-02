// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

// Smooth pack, job 2: the texture cache's new parts with made-up images. The texture cache itself
// needs a Vulkan device, so these test the decisions and the copy it uses.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <thread>
#include <vector>
#include <gtest/gtest.h>
#include "common/parallel_copy.h"
#include "video_core/texture_cache/burst_probe.h"
#include "video_core/texture_cache/keep_policy.h"

using namespace VideoCore;

// ---- burst probe ----

static Burst::Record Rec(uint64_t addr, uint64_t size, uint64_t fp, Burst::Why why) {
    Burst::Record r;
    r.addr = addr;
    r.size = size;
    r.fp = fp;
    r.why = why;
    return r;
}

TEST(BurstProbe, SameTexturesReturnAreCountedAsSeen) {
    Burst::Probe p;
    Burst::Summary s;
    // Face-off 1: 80 images of 3 MB, all new.
    for (uint64_t i = 0; i < 80; ++i) {
        p.Add(100, Rec(0x1000000 * (i + 1), 3u << 20, 1000 + i, Burst::Why::New), 10.0);
    }
    ASSERT_TRUE(p.EndFrameIfNew(101, s));
    EXPECT_EQ(s.images, 80u);
    EXPECT_EQ(s.same_bytes, 0u);
    // The collector throws them away during the replay.
    for (uint64_t i = 0; i < 80; ++i) {
        p.NoteFree(0x1000000 * (i + 1), 3u << 20, 1000 + i, Burst::Freed::Gc, 30.0);
    }
    // Face-off 2: the same 80 come back.
    for (uint64_t i = 0; i < 80; ++i) {
        double ago = -1;
        const auto why = p.ClassifyNew(0x1000000 * (i + 1), 3u << 20, 40.0, &ago);
        EXPECT_EQ(why, Burst::Why::NewAfterGc);
        EXPECT_NEAR(ago, 10.0, 1e-9);
        p.Add(2000, Rec(0x1000000 * (i + 1), 3u << 20, 1000 + i, why), 40.0);
    }
    ASSERT_TRUE(p.EndFrameIfNew(2001, s));
    EXPECT_EQ(s.same_images, 80u);
    EXPECT_EQ(s.same_bytes, 80ull * (3u << 20));
    EXPECT_EQ(s.bytes_by_why[int(Burst::Why::NewAfterGc)], 80ull * (3u << 20));
}

TEST(BurstProbe, NewContentIsNotSeenAndSmallFramesAreNoBurst) {
    Burst::Probe p;
    Burst::Summary s;
    for (uint64_t i = 0; i < 80; ++i) {
        p.Add(1, Rec(0x1000 * i, 3u << 20, 5000 + i, Burst::Why::New), 1.0);
    }
    ASSERT_TRUE(p.EndFrameIfNew(2, s));
    for (uint64_t i = 0; i < 80; ++i) {
        p.Add(3, Rec(0x1000 * i, 3u << 20, 9000 + i, Burst::Why::NewAfterUnmap), 60.0);
    }
    ASSERT_TRUE(p.EndFrameIfNew(4, s));
    EXPECT_EQ(s.same_bytes, 0u);
    p.Add(5, Rec(0x1, 1u << 20, 1, Burst::Why::CpuWrite), 61.0);
    EXPECT_FALSE(p.EndFrameIfNew(6, s)); // 1 MB is no burst
}

TEST(BurstProbe, OldFreesAndOldUploadsExpire) {
    Burst::Probe p;
    Burst::Summary s;
    p.NoteFree(0x5000, 4096, 7, Burst::Freed::Unmap, 0.0);
    EXPECT_EQ(p.ClassifyNew(0x5000, 4096, 10.0, nullptr), Burst::Why::NewAfterUnmap);
    EXPECT_EQ(p.ClassifyNew(0x5000, 4096, 1000.0, nullptr), Burst::Why::New);
    p.Add(1, Rec(0x5000, 70u << 20, 42, Burst::Why::New), 0.0);
    ASSERT_TRUE(p.EndFrameIfNew(2, s));
    p.Add(3, Rec(0x5000, 70u << 20, 42, Burst::Why::New), 1000.0);
    ASSERT_TRUE(p.EndFrameIfNew(4, s));
    EXPECT_EQ(s.same_bytes, 0u) << "an upload older than 300 s does not count";
}

// ---- keep policy ----

TEST(KeepPolicy, MarksOnlyRightAfterAReturn) {
    EXPECT_EQ(KeepPolicy::MarkFor(0, 0, 50), 0u);    // no return yet
    EXPECT_EQ(KeepPolicy::MarkFor(4, 1000, 1000), 4u);
    EXPECT_EQ(KeepPolicy::MarkFor(4, 1000, 1240), 4u);
    EXPECT_EQ(KeepPolicy::MarkFor(4, 1000, 1241), 0u); // long after the face-off
}

TEST(KeepPolicy, KeepsLastReturnsWhileMemoryHasRoom) {
    const uint64_t critical = 5760ull << 20;
    EXPECT_FALSE(KeepPolicy::Keep(false, 4, 4, 1, critical)) << "off: 1.1.8 path";
    EXPECT_TRUE(KeepPolicy::Keep(true, 4, 4, 4000ull << 20, critical));
    EXPECT_TRUE(KeepPolicy::Keep(true, 4, 6, 4000ull << 20, critical));
    EXPECT_FALSE(KeepPolicy::Keep(true, 4, 7, 4000ull << 20, critical)) << "3 returns later";
    EXPECT_FALSE(KeepPolicy::Keep(true, 0, 7, 0, critical)) << "never marked";
    EXPECT_FALSE(KeepPolicy::Keep(true, 4, 4, critical, critical)) << "memory tight: collect";
    // A 4 GB card: the collector's critical mark is about 2.9 GB of a 3.6 GB budget.
    EXPECT_FALSE(KeepPolicy::Keep(true, 4, 4, 2950ull << 20, 2880ull << 20));
}

// A model of the cache around the policy: write, unmap, reuse of an address and eviction. The
// real texture cache frees on unmap and marks dirty on a write without asking the policy; this
// model follows the same order, so that the test fails if the policy is ever used for those.
struct ModelImage {
    uint64_t addr;
    std::vector<uint8_t> gpu_copy;
    uint32_t mark = 0;
    bool dirty = false;
    bool alive = true;
};

struct ModelCache {
    std::vector<uint8_t> guest = std::vector<uint8_t>(1 << 20);
    std::vector<ModelImage> images;
    uint32_t epoch = 0;
    uint64_t return_frame = 0, frame = 0;
    bool keep = true;
    uint64_t used = 0, critical = 100;

    ModelImage& Use(uint64_t addr, size_t size) {
        for (auto& im : images) {
            if (im.alive && im.addr == addr) {
                if (im.dirty) {
                    im.gpu_copy.assign(guest.begin() + addr, guest.begin() + addr + size);
                    im.dirty = false;
                }
                if (auto m = KeepPolicy::MarkFor(epoch, return_frame, frame)) {
                    im.mark = m;
                }
                return im;
            }
        }
        images.push_back({addr, {guest.begin() + addr, guest.begin() + addr + size}});
        images.back().mark = KeepPolicy::MarkFor(epoch, return_frame, frame);
        return images.back();
    }
    void Write(uint64_t addr, uint8_t v) {
        guest[addr] = v;
        for (auto& im : images) {
            if (im.alive && addr >= im.addr && addr < im.addr + im.gpu_copy.size()) {
                im.dirty = true; // tracking, independent of the policy
            }
        }
    }
    void Unmap(uint64_t addr) {
        for (auto& im : images) {
            if (im.addr == addr) {
                im.alive = false; // UnmapMemory frees without asking the policy
            }
        }
    }
    void Gc() {
        for (auto& im : images) {
            if (im.alive && !KeepPolicy::Keep(keep, im.mark, epoch, used, critical)) {
                im.alive = false;
            }
        }
    }
    size_t Alive() const {
        return std::count_if(images.begin(), images.end(), [](auto& i) { return i.alive; });
    }
};

TEST(KeepPolicy, ModelRightContentAfterWriteUnmapReuseAndEviction) {
    ModelCache c;
    c.guest[0x100] = 1;
    c.epoch = 1, c.return_frame = 10, c.frame = 12;
    c.Use(0x100, 64);
    c.frame = 2000;
    c.Gc();
    ASSERT_EQ(c.Alive(), 1u) << "kept through the replay";
    c.Write(0x100, 2); // the game writes the kept texture
    EXPECT_EQ(c.Use(0x100, 64).gpu_copy[0], 2) << "a kept texture still takes the new content";
    c.Unmap(0x100);
    EXPECT_EQ(c.Alive(), 0u) << "unmap frees a kept texture";
    c.guest[0x100] = 3; // new data at the same address
    EXPECT_EQ(c.Use(0x100, 64).gpu_copy[0], 3) << "reuse of an address uploads the new content";
    c.used = 100; // memory tight
    c.Gc();
    EXPECT_EQ(c.Alive(), 0u) << "evicted when memory is tight";
}

// ---- parallel copy ----

namespace {
constexpr uint64_t kPage = 16 << 10;
// Same shape as MemoryManager::CopySparseMemory: 16 KB pages, a missing page reads as zeros.
void SparseCopy(const std::vector<const uint8_t*>& pages, uint64_t va, uint8_t* dst, uint64_t n) {
    while (n) {
        const uint64_t page = va / kPage, off = va % kPage;
        const uint64_t len = std::min(kPage - off, n);
        if (pages[page]) {
            std::memcpy(dst, pages[page] + off, len);
        } else {
            std::memset(dst, 0, len);
        }
        n -= len, va += len, dst += len;
    }
}
} // namespace

TEST(ParallelCopy, SameBytesAsOneCopyWithHolesAndOddSizes) {
    std::mt19937_64 rnd{5};
    const uint64_t total = 64ull << 20;
    std::vector<uint8_t> backing(total);
    for (auto& b : backing) {
        b = uint8_t(rnd());
    }
    std::vector<const uint8_t*> pages(total / kPage);
    for (size_t i = 0; i < pages.size(); ++i) {
        pages[i] = (i % 37 == 5) ? nullptr : backing.data() + i * kPage;
    }
    for (uint64_t size : {uint64_t(100), uint64_t(512 << 10) + 3, uint64_t(3u << 20) + 777,
                          uint64_t(40u << 20)}) {
        for (uint64_t va : {uint64_t(0), uint64_t(12345), uint64_t(kPage * 3 + 17)}) {
            std::vector<uint8_t> a(size, 0xcd), b(size, 0xab);
            SparseCopy(pages, va, a.data(), size);
            Common::ParallelCopy::Run(size, kPage, [&](uint64_t begin, uint64_t end) {
                SparseCopy(pages, va + begin, b.data() + begin, end - begin);
            });
            ASSERT_EQ(a, b) << "size " << size << " at " << va;
        }
    }
}

TEST(ParallelCopy, ManyCallersAtOnceAllFinish) {
    std::vector<std::thread> callers;
    std::atomic<int> ok{0};
    for (int t = 0; t < 4; ++t) {
        callers.emplace_back([&, t] {
            std::vector<uint8_t> src(4u << 20, uint8_t(t + 1)), dst(src.size());
            for (int k = 0; k < 20; ++k) {
                std::fill(dst.begin(), dst.end(), 0);
                Common::ParallelCopy::Run(src.size(), 4096, [&](uint64_t b, uint64_t e) {
                    std::memcpy(dst.data() + b, src.data() + b, e - b);
                });
                if (dst == src) {
                    ok.fetch_add(1);
                }
            }
        });
    }
    for (auto& c : callers) {
        c.join();
    }
    EXPECT_EQ(ok.load(), 80);
}

// tools/burst_report.py reads this line; keep the two in step.
TEST(BurstProbe, SummaryLineFormat) {
    Burst::Summary s;
    s.frame = 1000;
    s.images = 80;
    s.bytes = 250ull << 20;
    s.bytes_by_why[int(Burst::Why::NewAfterGc)] = 240ull << 20;
    s.bytes_by_why[int(Burst::Why::CpuWrite)] = 10ull << 20;
    s.same_bytes = 240ull << 20;
    s.same_images = 77;
    EXPECT_EQ(Burst::FormatSummary(s),
              "gpu frame 1000: 80 images 250 MB; MB by reason: new-after-gc 240 cpu-write 10; same "
              "content uploaded in the last 300 s: 240 MB in 77 images");
}

// ---- job 4b: the region memo ----
#include "video_core/texture_cache/region_memo.h"

TEST(RegionMemo, StaysValidWhenAnotherRegionChanges) {
    auto* g = new VideoCore::RegionGenerations; // 16 KB: not on the stack
    g->Bump(0x10000000, 4u << 20); // a texture registered at 256 MB
    const uint64_t jersey = g->Stamp(0x10000000, 4u << 20);
    EXPECT_NE(jersey, 0u);
    for (int i = 0; i < 100; ++i) {
        g->Bump(0x40000000 + uint64_t(i) * (8u << 20), 1u << 20); // the collector frees far away
    }
    // A collision of the 4096 buckets may still make it stale; these addresses do not collide.
    EXPECT_EQ(g->Stamp(0x10000000, 4u << 20), jersey) << "memo survives changes elsewhere";
    delete g;
}

TEST(RegionMemo, AnyChangeInsideTheRegionMakesItStale) {
    auto* g = new VideoCore::RegionGenerations;
    g->Bump(0x10000000, 4u << 20);
    const uint64_t s = g->Stamp(0x10000000, 4u << 20);
    g->Bump(0x10000000 + (3u << 20), 4096); // a new image in the last MB of the region
    EXPECT_NE(g->Stamp(0x10000000, 4u << 20), s);
    const uint64_t s2 = g->Stamp(0x10000000, 4u << 20);
    g->Bump(0x0ff00000, 2u << 20); // one that starts before and reaches into it
    EXPECT_NE(g->Stamp(0x10000000, 4u << 20), s2);
    delete g;
}
