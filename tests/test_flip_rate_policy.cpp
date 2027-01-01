// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include "core/frame_draw_counter.h"
#include "video_core/renderer_vulkan/host_passes/flip_rate_policy.h"

using namespace Vulkan::HostPasses::FlipRate;

TEST(FlipRatePolicy, RequestZeroIsFullSpeedAtOnceOnFirstFrameAndAlways) {
    // Even a fresh policy hearing request 0 and many draws must not wait or pick 30.
    Policy policy;
    const auto first = policy.Update(0, 5000, 0.0);
    EXPECT_EQ(first.rate, Rate::Full60);
    EXPECT_FALSE(first.switched);

    // From 30 back to request 0: the very first play frame is full speed, not held at 30.
    policy.Update(1, HeavyMinDraws, 0.0);
    ASSERT_EQ(policy.Update(1, HeavyMinDraws, SwitchHoldSeconds).rate, Rate::Half30);
    const auto play = policy.Update(0, 5000, SwitchHoldSeconds + 0.001);
    EXPECT_EQ(play.rate, Rate::Full60);
    EXPECT_TRUE(play.switched);
}

TEST(FlipRatePolicy, RequestOneHeavySwitchesTo30OnlyAfterHoldAndStays) {
    Policy policy;
    EXPECT_EQ(policy.Update(1, HeavyMinDraws, 0.0).rate, Rate::Full60);
    EXPECT_EQ(policy.Update(1, HeavyMinDraws, 0.29).rate, Rate::Full60);
    const auto switched = policy.Update(1, HeavyMinDraws, 0.30);
    EXPECT_EQ(switched.rate, Rate::Half30);
    EXPECT_TRUE(switched.switched);
    const auto steady = policy.Update(1, HeavyMinDraws, 0.31);
    EXPECT_EQ(steady.rate, Rate::Half30);
    EXPECT_FALSE(steady.switched);
}

TEST(FlipRatePolicy, RequestOneLightStaysAtFullAndNeedsHoldToGoBack) {
    Policy policy;
    EXPECT_EQ(policy.Update(1, 100, 0.0).rate, Rate::Full60);
    EXPECT_EQ(policy.Update(1, 5000, 0.0).rate, Rate::Full60);
    ASSERT_EQ(policy.Update(1, 5000, 0.30).rate, Rate::Half30);

    // Light frames below LightMaxDraws must stay at 30 until the whole hold has passed.
    EXPECT_EQ(policy.Update(1, 100, 0.60).rate, Rate::Half30);
    EXPECT_EQ(policy.Update(1, 100, 0.89).rate, Rate::Half30);
    const auto back = policy.Update(1, 100, 0.90);
    EXPECT_EQ(back.rate, Rate::Full60);
    EXPECT_TRUE(back.switched);
}

TEST(FlipRatePolicy, RequestOneGapAndInterruptedRunsDoNotSwitchOrFlicker) {
    Policy policy;
    // Gap draws (between the two limits) keep the current rate and cancel a pending switch.
    EXPECT_EQ(policy.Update(1, HeavyMinDraws, 0.0).rate, Rate::Full60);
    EXPECT_EQ(policy.Update(1, LightMaxDraws + 1, 0.20).rate, Rate::Full60);
    EXPECT_EQ(policy.Update(1, HeavyMinDraws, 0.21).rate, Rate::Full60);
    EXPECT_EQ(policy.Update(1, HeavyMinDraws, 0.50).rate, Rate::Full60); // hold restarted at 0.21

    // One short heavy spike does not switch, and going to 30 needs a new full hold.
    Policy spike;
    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(spike.Update(1, HeavyMinDraws, i * 0.02).rate, Rate::Full60);
    }
    EXPECT_EQ(spike.Update(1, 100, 0.18).rate, Rate::Full60);
    EXPECT_EQ(spike.Update(1, HeavyMinDraws, 0.19).rate, Rate::Full60);

    // Once at 30, a short light dip between heavy frames does not return to 60.
    Policy drops;
    EXPECT_EQ(drops.Update(1, HeavyMinDraws, 0.0).rate, Rate::Full60);
    ASSERT_EQ(drops.Update(1, HeavyMinDraws, SwitchHoldSeconds).rate, Rate::Half30);
    EXPECT_EQ(drops.Update(1, 100, 0.40).rate, Rate::Half30);
    EXPECT_EQ(drops.Update(1, HeavyMinDraws, 0.50).rate, Rate::Half30);
    EXPECT_EQ(drops.Update(1, 100, 0.60).rate, Rate::Half30);
    EXPECT_EQ(drops.Update(1, 100, 0.80).rate, Rate::Half30);
    EXPECT_EQ(drops.Update(1, 100, 0.90).rate, Rate::Full60);
}

TEST(FlipRatePolicy, LowerAndHigherLimitsUseTheSameGapAndHold) {
    const Policy::Config lower{LightMaxDraws * 8 / 10, HeavyMinDraws * 8 / 10,
                               SwitchHoldSeconds};
    Policy low(lower);
    EXPECT_EQ(low.Update(1, lower.heavy_min_draws - 1, 0.0).rate, Rate::Full60);
    EXPECT_EQ(low.Update(1, lower.heavy_min_draws, 0.0).rate, Rate::Full60);
    EXPECT_EQ(low.Update(1, lower.heavy_min_draws, SwitchHoldSeconds).rate, Rate::Half30);

    const Policy::Config higher{LightMaxDraws * 12 / 10, HeavyMinDraws * 12 / 10,
                                SwitchHoldSeconds};
    Policy high(higher);
    EXPECT_EQ(high.Update(1, higher.heavy_min_draws - 1, 0.0).rate, Rate::Full60);
    EXPECT_EQ(high.Update(1, higher.heavy_min_draws, 0.0).rate, Rate::Full60);
    EXPECT_EQ(high.Update(1, higher.heavy_min_draws, SwitchHoldSeconds).rate, Rate::Half30);
}

TEST(FlipRatePolicy, RequestTwoStaysAt30AndNeverOpensTo60) {
    Policy policy;
    const auto first = policy.Update(2, 0, 0.0);
    EXPECT_EQ(first.rate, Rate::Half30);
    EXPECT_TRUE(first.switched);
    // Even light menu draws under request 2 stay at 30; request 0 still returns to 60 at once.
    EXPECT_EQ(policy.Update(2, 100, 1.0).rate, Rate::Half30);
    EXPECT_FALSE(policy.Update(2, 100, 1.0).switched);
    EXPECT_EQ(policy.Update(0, 100, 2.0).rate, Rate::Full60);
}

TEST(FlipRatePolicy, AutomaticRateOnlyAppliesAt60Hz) {
    EXPECT_TRUE(AutoRateApplies(60));
    for (const uint32_t hz : {30u, 50u, 59u, 61u, 75u, 120u, 144u}) {
        EXPECT_FALSE(AutoRateApplies(hz)) << hz;
    }
}

// The game is a frame ahead (three display buffers): when one frame is shown the next is already
// waiting, and the present thread decides about it at once, before any new draw.
TEST(FlipRatePolicy, HeavyCutsceneWithAFrameAlreadyWaitingStaysAt30) {
    Policy policy;
    FrameDrawCounter counter;
    double now = 0.0;
    int switches = 0;
    for (int frame = 0; frame < 300; ++frame) {
        for (int draw = 0; draw < 1800; ++draw) {
            counter.Add();
        }
        counter.EndFrame();
        const auto decision = policy.Update(1, counter.LastFrame(), now);
        switches += decision.switched;
        now += decision.rate == Rate::Half30 ? 1.0 / 30 : 1.0 / 60;
    }
    EXPECT_EQ(policy.Current(), Rate::Half30);
    EXPECT_EQ(switches, 1);
}

TEST(FlipRatePolicy, PartOfTheNextFrameDoesNotChangeTheCount) {
    FrameDrawCounter counter;
    for (int draw = 0; draw < 500; ++draw) {
        counter.Add();
    }
    EXPECT_EQ(counter.EndFrame(), 500);
    for (int draw = 0; draw < 400; ++draw) {
        counter.Add(); // belongs to the next frame
    }
    EXPECT_EQ(counter.LastFrame(), 500u);
}
