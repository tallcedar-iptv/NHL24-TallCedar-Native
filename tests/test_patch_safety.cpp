// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <gtest/gtest.h>

#include "common/nhl_limits.h"
#include "common/pattern_match.h"
#include "core/instruction_overlap.h"

namespace MemoryPatcher {
namespace {

TEST(PatternMatchSafety, MissingSignatureWritesNothing) {
    EXPECT_EQ(ClassifyPatternMatch(0, 0), PatternMatchResult::Missing);
}

TEST(PatternMatchSafety, OneSignatureIsApplied) {
    EXPECT_EQ(ClassifyPatternMatch(0x410000, 1), PatternMatchResult::Unique);
}

TEST(PatternMatchSafety, TwoSignaturesWriteNothing) {
    EXPECT_EQ(ClassifyPatternMatch(0x410000, 2), PatternMatchResult::Ambiguous);
}

} // namespace
} // namespace MemoryPatcher

namespace Core {
namespace {

TEST(InstructionOverlapSafety, DisjointInstructionsAreLeftAlone) {
    const std::array ranges{InstructionRange{0x1000, 4}, InstructionRange{0x1004, 2},
                            InstructionRange{0x1006, 3}};
    EXPECT_TRUE(FindOverlappingInstructionAddresses(ranges).empty());
}

TEST(InstructionOverlapSafety, NestedInstructionMarksBoth) {
    const std::array ranges{InstructionRange{0x1000, 10}, InstructionRange{0x1002, 2}};
    const std::set<uintptr_t> expected{0x1000, 0x1002};
    EXPECT_EQ(FindOverlappingInstructionAddresses(ranges), expected);
}

TEST(InstructionOverlapSafety, SplitInstructionMarksBoth) {
    const std::array ranges{InstructionRange{0x1000, 10}, InstructionRange{0x1008, 4}};
    const std::set<uintptr_t> expected{0x1000, 0x1008};
    EXPECT_EQ(FindOverlappingInstructionAddresses(ranges), expected);
}

TEST(InstructionOverlapSafety, ChainOfOverlapsMarksEveryInstruction) {
    const std::array ranges{InstructionRange{0x1000, 4}, InstructionRange{0x1003, 4},
                            InstructionRange{0x1006, 4}};
    const std::set<uintptr_t> expected{0x1000, 0x1003, 0x1006};
    EXPECT_EQ(FindOverlappingInstructionAddresses(ranges), expected);
}

TEST(InstructionOverlapSafety, InputOrderDoesNotMatter) {
    const std::array ranges{InstructionRange{0x1008, 4}, InstructionRange{0x1000, 10}};
    const std::set<uintptr_t> expected{0x1000, 0x1008};
    EXPECT_EQ(FindOverlappingInstructionAddresses(ranges), expected);
}

} // namespace
} // namespace Core

namespace NhlLimits {
namespace {

TEST(CmaskLimit, UnknownSizeIsNoLimit) {
    EXPECT_EQ(CmaskBytes(0, 1080, 1), 0u);
    EXPECT_EQ(CmaskBytes(1920, 0, 1), 0u);
}

TEST(CmaskLimit, CoversTheWholePicture) {
    // 1920x1080: 2048x2048 padded, 256x256 tiles of half a byte
    EXPECT_EQ(CmaskBytes(1920, 1080, 1), 32768u);
    EXPECT_EQ(CmaskBytes(832, 112, 1), 8192u);
    EXPECT_EQ(CmaskBytes(832, 112, 6), 6u * 8192u);
    EXPECT_EQ(CmaskBytes(832, 112, 0), 8192u);
}

TEST(HangWatch, StandingStillForTheLimitIsAHang) {
    HangWatch w{10};
    for (int i = 0; i < 14; ++i) {
        EXPECT_FALSE(w.Add(2, true, 10, 30));
    }
    EXPECT_TRUE(w.Add(2, true, 10, 30));
}

TEST(HangWatch, AnyProgressStartsAgain) {
    HangWatch w{10};
    for (int i = 0; i < 100; ++i) {
        EXPECT_FALSE(w.Add(2, true, 10 + i / 10, 30));
    }
}

TEST(HangWatch, WorkNotHandedOverYetIsNoHang) {
    HangWatch w{10};
    for (int i = 0; i < 100; ++i) {
        EXPECT_FALSE(w.Add(2, false, 10, 30)); // the game is paused or compiles shaders
    }
}

TEST(HangWatch, ZeroWaitsForever) {
    HangWatch w{10};
    for (int i = 0; i < 1000; ++i) {
        EXPECT_FALSE(w.Add(2, true, 10, 0));
    }
}

TEST(RenderResolution, OnlyTheFourSizes) {
    EXPECT_EQ(ParseRenderResolution("1280x720"), (Resolution{1280, 720}));
    EXPECT_EQ(ParseRenderResolution("1920x1080"), (Resolution{1920, 1080}));
    EXPECT_EQ(ParseRenderResolution("2560x1440"), (Resolution{2560, 1440}));
    EXPECT_EQ(ParseRenderResolution("3840x2160"), (Resolution{3840, 2160}));
    for (const auto* bad : {"", "0x0", "1600x900", "1920x1080 ", "1920X1080", "99999x99999"}) {
        EXPECT_FALSE(ParseRenderResolution(bad)) << bad;
    }
}

} // namespace
} // namespace NhlLimits
