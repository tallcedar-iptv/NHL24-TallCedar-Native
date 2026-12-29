// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <gtest/gtest.h>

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
