// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include "common/pattern_match.h"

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
