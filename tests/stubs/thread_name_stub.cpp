// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

// For tests that use code which names its threads, without common/thread.cpp and its kernel parts.
namespace Common {
void SetCurrentThreadName(const char*) {}
} // namespace Common
