// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include "video_core/renderer_vulkan/host_passes/frame_gen_policy.h"

using namespace Vulkan::HostPasses::FrameGen;

namespace {

constexpr std::string_view DllSlInterposer = "sl.interposer.dll";

} // namespace

TEST(FrameGenPolicy, LoaderStaysPlainWhenSwitchIsOff) {
    const auto decision = DecideLoader({false, true, true, {}});
    EXPECT_EQ(decision.loader, Loader::Plain);
    EXPECT_EQ(decision.reason, "off");
}

TEST(FrameGenPolicy, LoaderStaysPlainWhenNotBuilt) {
    const auto decision = DecideLoader({true, false, true, {}});
    EXPECT_EQ(decision.loader, Loader::Plain);
    EXPECT_EQ(decision.reason, "not-built");
}

TEST(FrameGenPolicy, LoaderStaysPlainWhenHeadless) {
    const auto decision = DecideLoader({true, true, false, {}});
    EXPECT_EQ(decision.loader, Loader::Plain);
    EXPECT_EQ(decision.reason, "headless");
}

TEST(FrameGenPolicy, LoaderStaysPlainWhenAnyDllIsMissing) {
    const auto decision = DecideLoader({true, true, true, DllSlInterposer});
    EXPECT_EQ(decision.loader, Loader::Plain);
    EXPECT_EQ(decision.reason, "dll-missing");
}

TEST(FrameGenPolicy, LoaderUsesStreamlineOnlyWhenEverythingIsThere) {
    const auto decision = DecideLoader({true, true, true, {}});
    EXPECT_EQ(decision.loader, Loader::Streamline);
    EXPECT_EQ(decision.reason, "ok");
}

TEST(FrameGenPolicy, FramesToGenerateClampsRequestAndDriverMaximum) {
    EXPECT_EQ(FramesToGenerate(0, 0), 1u);
    EXPECT_EQ(FramesToGenerate(1, 0), 1u);
    EXPECT_EQ(FramesToGenerate(2, 1), 1u);
    EXPECT_EQ(FramesToGenerate(2, 0), 1u);
    EXPECT_EQ(FramesToGenerate(3, 2), 2u);
    EXPECT_EQ(FramesToGenerate(3, 5), 3u);
    EXPECT_EQ(FramesToGenerate(9, 5), 3u);
}

TEST(FrameGenPolicy, ModeGateTurnsOnAfterEligibleFramesAndOffAfterIneligible) {
    ModeGate gate(ModeGate::Config{2, 2, false});
    EXPECT_FALSE(gate.Update({true, true}).on);
    const auto on = gate.Update({true, true});
    EXPECT_TRUE(on.on);
    EXPECT_TRUE(on.changed);
    const auto stay_on = gate.Update({false, true});
    EXPECT_TRUE(stay_on.on);
    EXPECT_FALSE(stay_on.changed);
    const auto off = gate.Update({false, true});
    EXPECT_FALSE(off.on);
    EXPECT_TRUE(off.changed);
    const auto stay_off = gate.Update({false, true});
    EXPECT_FALSE(stay_off.on);
    EXPECT_FALSE(stay_off.changed);
}

TEST(FrameGenPolicy, ModeGateFailureKeepsFirstReasonAndNeverTurnsOn) {
    ModeGate gate;
    EXPECT_FALSE(gate.Fail("adapter"));
    EXPECT_TRUE(gate.Failed());
    gate.Fail("tag");
    const auto step = gate.Update({true, true});
    EXPECT_FALSE(step.on);
    EXPECT_FALSE(step.changed);
    EXPECT_EQ(step.reason, "adapter");
}

TEST(FrameGenPolicy, ModeGateHoldNeverTurnsOn) {
    ModeGate gate(ModeGate::Config{1, 1, true});
    const auto step = gate.Update({true, true});
    EXPECT_FALSE(step.on);
    EXPECT_FALSE(step.changed);
    EXPECT_EQ(step.reason, "hold");
}

TEST(FrameGenPolicy, ModeSequencerTurnsOnWithRecreateThenOptions) {
    ModeSequencer seq(2);
    auto out = seq.BeforePresent(true);
    EXPECT_TRUE(out.request_recreate);
    EXPECT_FALSE(out.set_options);
    EXPECT_TRUE(seq.FrameGenPresentMode());
    out = seq.Recreated(true);
    EXPECT_TRUE(out.set_options);
    EXPECT_TRUE(out.options_on);
    EXPECT_EQ(seq.Current(), ModeSequencer::State::On);
    out = seq.BeforePresent(true);
    EXPECT_FALSE(out.set_options);
    EXPECT_FALSE(out.request_recreate);
}

TEST(FrameGenPolicy, ModeSequencerTurnsOffOptionsThenPresentThenRecreate) {
    ModeSequencer seq(2);
    (void)seq.BeforePresent(true);
    (void)seq.Recreated(true);
    auto out = seq.BeforePresent(false);
    EXPECT_TRUE(out.set_options);
    EXPECT_FALSE(out.options_on);
    EXPECT_FALSE(out.request_recreate);
    out = seq.BeforePresent(false);
    EXPECT_TRUE(out.request_recreate);
    EXPECT_FALSE(out.set_options);
    out = seq.Recreated(false);
    EXPECT_FALSE(out.set_options);
    EXPECT_EQ(seq.Current(), ModeSequencer::State::Off);
    EXPECT_FALSE(seq.FrameGenPresentMode());
}

TEST(FrameGenPolicy, ModeSequencerOutsideRecreateTurnsOffAndCoolsDown) {
    ModeSequencer seq(3);
    (void)seq.BeforePresent(true);
    (void)seq.Recreated(true);
    auto out = seq.OutsideRecreate();
    EXPECT_TRUE(out.set_options);
    EXPECT_FALSE(out.options_on);
    EXPECT_EQ(seq.Current(), ModeSequencer::State::Off);
    EXPECT_FALSE(seq.BeforePresent(true).request_recreate);
    EXPECT_FALSE(seq.BeforePresent(true).request_recreate);
    EXPECT_TRUE(seq.BeforePresent(true).request_recreate);
}

TEST(FrameGenPolicy, PresentModeForUsesMailboxOrImmediateOnlyForFrameGen) {
    EXPECT_EQ(PresentModeFor(false, PresentMode::Fifo, true, true), PresentMode::Fifo);
    EXPECT_EQ(PresentModeFor(true, PresentMode::Fifo, true, true), PresentMode::Mailbox);
    EXPECT_EQ(PresentModeFor(true, PresentMode::Fifo, false, true), PresentMode::Immediate);
    EXPECT_EQ(PresentModeFor(true, PresentMode::Fifo, false, false), PresentMode::Fifo);
    EXPECT_EQ(PresentModeFor(true, PresentMode::Mailbox, true, true), PresentMode::Mailbox);
    EXPECT_EQ(PresentModeFor(true, PresentMode::Immediate, true, true), PresentMode::Immediate);
}

TEST(FrameGenPolicy, FrameLedgerRemembersRecentTaggedFramesOnly) {
    FrameLedger ledger;
    EXPECT_FALSE(ledger.WasTagged(0));
    EXPECT_FALSE(ledger.WasTagged(1));
    ledger.Tagged(1);
    EXPECT_TRUE(ledger.WasTagged(1));
    EXPECT_FALSE(ledger.WasTagged(2));
    EXPECT_EQ(ledger.LastTagged(), 1u);
    for (uint64_t frame = 2; frame <= 64; ++frame) {
        ledger.Tagged(frame);
    }
    EXPECT_TRUE(ledger.WasTagged(1));
    ledger.Tagged(65);
    EXPECT_FALSE(ledger.WasTagged(1));
    EXPECT_TRUE(ledger.WasTagged(2));
    EXPECT_TRUE(ledger.WasTagged(64));
    EXPECT_EQ(ledger.LastTagged(), 65u);
}
