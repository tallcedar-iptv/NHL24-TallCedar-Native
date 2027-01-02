// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <gtest/gtest.h>
#include "common/ab_switch.h"

using namespace AbSwitch;

TEST(AbSwitch, UnsetMeansNoTest) {
    const Spec spec = ParseSpec("");
    EXPECT_FALSE(spec.valid);
    EXPECT_TRUE(spec.names.empty());
}

TEST(AbSwitch, DefaultPeriodIs60Seconds) {
    const Spec spec = ParseSpec("NHLPORT_TC_PARALLEL_COPY");
    ASSERT_TRUE(spec.valid);
    EXPECT_EQ(spec.period_s, 60.0);
    EXPECT_FALSE(spec.per_return);
    ASSERT_EQ(spec.names.size(), 1u);
}

TEST(AbSwitch, SeveralSwitchesAndSeconds) {
    const Spec spec = ParseSpec("NHLPORT_TC_PARALLEL_COPY, NHLPORT_GPU_THREAD_PRIORITY:30");
    ASSERT_TRUE(spec.valid);
    EXPECT_EQ(spec.period_s, 30.0);
    EXPECT_EQ(spec.names.size(), 2u);
}

TEST(AbSwitch, PerReturnToPlay) {
    const Spec spec = ParseSpec("NHLPORT_TC_KEEP_RETURN:play");
    ASSERT_TRUE(spec.valid);
    EXPECT_TRUE(spec.per_return);
}

TEST(AbSwitch, SwitchesReadOnceAreRejected) {
    const Spec spec = ParseSpec("NHLPORT_MIP_MEMO,NHLPORT_STREAMED,NHLPORT_TC_PARALLEL_COPY");
    ASSERT_TRUE(spec.valid);
    EXPECT_EQ(spec.names.size(), 1u);
    EXPECT_EQ(spec.rejected.size(), 2u);
    EXPECT_FALSE(ParseSpec("NHLPORT_MIP_MEMO").valid);
}

TEST(AbSwitch, MalformedSecondsMeanNoTest) {
    EXPECT_FALSE(ParseSpec("NHLPORT_TC_PARALLEL_COPY:abc").valid);
    EXPECT_FALSE(ParseSpec("NHLPORT_TC_PARALLEL_COPY:0").valid);
    EXPECT_FALSE(ParseSpec("NHLPORT_TC_PARALLEL_COPY:-5").valid);
}

TEST(AbSwitch, ClockSidesAlternate) {
    Sides sides{ParseSpec("NHLPORT_TC_PARALLEL_COPY:10")};
    sides.Tick(0.0);
    EXPECT_EQ(sides.Side(), 0);
    sides.Tick(9.99);
    EXPECT_EQ(sides.Side(), 0);
    sides.Tick(10.0);
    EXPECT_EQ(sides.Side(), 1);
    sides.Tick(25.0);
    EXPECT_EQ(sides.Side(), 0);
    sides.OnFlipRate(1);
    sides.OnFlipRate(0);
    EXPECT_EQ(sides.Side(), 0); // the clock decides, not the returns
}

TEST(AbSwitch, SideChangesAfterTheFaceOffNotAtIt) {
    Sides sides{ParseSpec("NHLPORT_TC_KEEP_RETURN:play")};
    sides.Tick(0.0);
    sides.OnFlipRate(0); // first call of the game: not a return
    sides.Tick(50.0);
    EXPECT_EQ(sides.Side(), 0);
    sides.OnFlipRate(1); // replay
    sides.OnFlipRate(0); // face-off 1: still the side the replay ran with
    sides.Tick(100.0);
    sides.Tick(104.9);
    EXPECT_EQ(sides.Side(), 0);
    sides.Tick(105.0);
    EXPECT_EQ(sides.Side(), 1);
    sides.OnFlipRate(0); // same rate again: nothing
    sides.Tick(130.0);
    EXPECT_EQ(sides.Side(), 1);
    sides.OnFlipRate(1);
    sides.OnFlipRate(0); // face-off 2: replay and face-off both with the switch on
    sides.Tick(200.0);
    EXPECT_EQ(sides.Side(), 1);
    sides.Tick(203.0);
    sides.OnFlipRate(1);
    sides.OnFlipRate(0); // another one before the change: the wait starts again
    sides.Tick(204.0);
    sides.Tick(206.0);
    EXPECT_EQ(sides.Side(), 1);
    sides.Tick(209.0);
    EXPECT_EQ(sides.Side(), 0);
    EXPECT_EQ(sides.Returns(), 3u);
    sides.Tick(1000.0); // the clock alone changes nothing
    EXPECT_EQ(sides.Side(), 0);
}

TEST(AbSwitch, UnsetVariableKeepsOwnValues) {
    // This process runs without NHLPORT_AB (ctest does not set it).
    ASSERT_EQ(std::getenv("NHLPORT_AB"), nullptr);
    const int slot = Slot("NHLPORT_TC_PARALLEL_COPY");
    EXPECT_EQ(slot, -1);
    EXPECT_TRUE(On(slot, true));
    EXPECT_FALSE(On(slot, false));
    EXPECT_EQ(CurrentSide(), -1);
    EXPECT_EQ(CurrentSide(1), -1);
    Tick(120.0);
    OnFlipRate(1);
    OnFlipRate(0);
    EXPECT_EQ(CurrentSide(), -1);
    EXPECT_EQ(CurrentSide(1), -1);
}

TEST(AbSwitch, TwoGroupsRunSideBySide) {
    const auto groups = ParseGroups(
        "NHLPORT_TC_KEEP_RETURN,NHLPORT_TC_PARALLEL_COPY:play;NHLPORT_GPU_THREAD_PRIORITY:60");
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_TRUE(groups[0].valid);
    EXPECT_TRUE(groups[0].per_return);
    EXPECT_EQ(groups[0].names.size(), 2u);
    EXPECT_TRUE(groups[1].valid);
    EXPECT_FALSE(groups[1].per_return);
    EXPECT_EQ(groups[1].period_s, 60.0);
    EXPECT_EQ(groups[1].names.size(), 1u);
}

TEST(AbSwitch, SwitchInTwoGroupsStaysInTheFirst) {
    const auto groups = ParseGroups("NHLPORT_TC_PARALLEL_COPY:play;NHLPORT_TC_PARALLEL_COPY:60");
    EXPECT_TRUE(groups[0].valid);
    EXPECT_FALSE(groups[1].valid);
    const auto one = ParseGroups("NHLPORT_TC_PARALLEL_COPY");
    EXPECT_TRUE(one[0].valid);
    EXPECT_FALSE(one[1].valid);
    EXPECT_FALSE(ParseGroups("")[0].valid);
}
