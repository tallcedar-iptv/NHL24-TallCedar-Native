// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>
#include "video_core/amdgpu/gpu_thread_priority.h"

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
