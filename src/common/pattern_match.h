// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>

namespace MemoryPatcher {

enum class PatternMatchResult {
    Missing,
    Unique,
    Ambiguous,
};

// A patch found by signature is written only when the signature occurs exactly once.
constexpr PatternMatchResult ClassifyPatternMatch(uintptr_t first, uint32_t matches) {
    if (first == 0 || matches == 0) {
        return PatternMatchResult::Missing;
    }
    return matches == 1 ? PatternMatchResult::Unique : PatternMatchResult::Ambiguous;
}

} // namespace MemoryPatcher
