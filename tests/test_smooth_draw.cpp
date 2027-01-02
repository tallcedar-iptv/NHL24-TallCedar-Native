// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdio>
#include <gtest/gtest.h>
#include "video_core/amdgpu/gpu_thread_priority.h"
#include "video_core/renderer_vulkan/same_state_filter.h"

using Vulkan::SameStateFilter;

TEST(SameStateFilter, OffBindsEveryTime) {
    SameStateFilter f;
    for (int i = 0; i < 5; ++i) {
        EXPECT_TRUE(f.NeedPipeline(false, 1, 42));
        EXPECT_TRUE(f.NeedVertexInput(false, 1, "abc", 3));
    }
}

TEST(SameStateFilter, SkipsOnlyTheSameStateInOneCommandBuffer) {
    SameStateFilter f;
    EXPECT_TRUE(f.NeedPipeline(true, 1, 42));
    EXPECT_FALSE(f.NeedPipeline(true, 1, 42));
    EXPECT_TRUE(f.NeedPipeline(true, 1, 43)) << "other pipeline";
    EXPECT_TRUE(f.NeedPipeline(true, 1, 42)) << "back to the first";
    EXPECT_TRUE(f.NeedPipeline(true, 2, 42)) << "new command buffer";
    EXPECT_TRUE(f.NeedVertexInput(true, 2, "abcd", 4));
    EXPECT_FALSE(f.NeedVertexInput(true, 2, "abcd", 4));
    EXPECT_TRUE(f.NeedVertexInput(true, 2, "abce", 4)) << "one byte differs";
    EXPECT_TRUE(f.NeedVertexInput(true, 2, "abc", 3)) << "shorter";
    EXPECT_FALSE(f.NeedVertexInput(true, 2, "abc", 3));
}

TEST(SameStateFilter, ForeignBindResetsBoth) {
    SameStateFilter f;
    f.NeedPipeline(true, 7, 1);
    f.NeedVertexInput(true, 7, "xy", 2);
    Vulkan::ForgetBoundState(); // a blit, host pass, compute or xfb capture bound a pipeline
    EXPECT_TRUE(f.NeedPipeline(true, 7, 1));
    EXPECT_TRUE(f.NeedVertexInput(true, 7, "xy", 2));
}

TEST(SameStateFilter, CostPerDraw) {
    // What one draw's check costs on this machine; the driver calls it saves cannot be measured
    // without a GPU.
    SameStateFilter f;
    unsigned char input[160] = {};
    const int n = 2'000'000;
    const auto t0 = std::chrono::steady_clock::now();
    int binds = 0;
    for (int i = 0; i < n; ++i) {
        binds += f.NeedPipeline(true, 1, 1000 + (i / 8) % 4);
        input[0] = static_cast<unsigned char>((i / 8) % 4);
        binds += f.NeedVertexInput(true, 1, input, sizeof(input));
    }
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / n;
    std::printf("[ cost ] same-state check: %.1f ns per draw (pipeline + 160-byte vertex input), %d of %d binds kept\n",
                ns, binds, 2 * n);
    EXPECT_LT(ns, 2000.0);
}

TEST(PriorityLatch, AppliesOnlyOnChange) {
    AmdGpu::PriorityLatch latch;
    EXPECT_TRUE(latch.Changed(false)) << "first wake applies the state";
    EXPECT_FALSE(latch.Changed(false));
    EXPECT_TRUE(latch.Changed(true)) << "A/B side changed";
    EXPECT_FALSE(latch.Changed(true));
    EXPECT_TRUE(latch.Changed(false));
}

#ifdef _WIN32
#include <windows.h>
// Windows only: runs on the owner's PC.
TEST(GpuThreadPriority, AboveNormalAndBack) {
    ASSERT_TRUE(AmdGpu::ApplyGpuThreadPriority(true));
    EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_ABOVE_NORMAL);
    ASSERT_TRUE(AmdGpu::ApplyGpuThreadPriority(false));
    EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_NORMAL);
}
#endif
