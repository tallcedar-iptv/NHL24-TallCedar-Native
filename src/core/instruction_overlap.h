// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <span>
#include <vector>

namespace Core {

struct InstructionRange {
    uintptr_t address;
    uintptr_t length;
};

// Returns every instruction address that overlaps another decoded instruction. A guessed jump
// target can lie inside an instruction, and then two decodings of the same bytes overlap; only
// one is real and nothing here tells which, so neither may be rewritten.
inline std::set<uintptr_t> FindOverlappingInstructionAddresses(
    std::span<const InstructionRange> instructions) {
    std::vector<InstructionRange> sorted(instructions.begin(), instructions.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const InstructionRange& left, const InstructionRange& right) {
                  return left.address < right.address;
              });

    std::set<uintptr_t> ambiguous;
    uintptr_t covered_until{};
    uintptr_t covering{};
    for (const auto& range : sorted) {
        const uintptr_t end = range.address + range.length;
        if (range.address < covered_until) {
            ambiguous.insert(covering);
            ambiguous.insert(range.address);
        }
        if (end > covered_until) {
            covered_until = end;
            covering = range.address;
        }
    }
    return ambiguous;
}

} // namespace Core
