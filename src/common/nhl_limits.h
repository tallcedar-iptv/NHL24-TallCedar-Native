// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>

// nhlport: small decisions without Vulkan or game memory, so tests/test_patch_safety.cpp can check them.
namespace NhlLimits {

/// Upper bound of the CMASK bytes of an image: 4 bits per 8x8 tile, pitch and height padded to 1024
/// pixels, every layer 4 KB aligned. 0 when the size is unknown: no limit. (From NHL24PC V3.2.)
[[nodiscard]] constexpr uint64_t CmaskBytes(uint32_t width, uint32_t height, uint32_t layers) {
    if (width == 0 || height == 0) {
        return 0;
    }
    const uint64_t tiles_x = ((uint64_t{width} + 1023) & ~uint64_t{1023}) / 8;
    const uint64_t tiles_y = ((uint64_t{height} + 1023) & ~uint64_t{1023}) / 8;
    return ((tiles_x * tiles_y / 2 + 4095) & ~uint64_t{4095}) * std::max<uint64_t>(layers, 1);
}

/// Tells a hung GPU from a slow one. Only time counts in which the awaited work was handed to the
/// GPU and the GPU finished nothing at all: compiling shaders, a paused game and a long queue that
/// still moves are not a hang.
class HangWatch {
public:
    explicit constexpr HangWatch(uint64_t gpu_tick) : last_tick{gpu_tick} {}

    /// After each wait of `seconds` that ran out. True when it is a hang. limit 0: never.
    constexpr bool Add(uint32_t seconds, bool submitted, uint64_t gpu_tick, uint32_t limit) {
        if (!submitted || gpu_tick != last_tick) {
            last_tick = gpu_tick;
            stalled = 0;
            return false;
        }
        stalled += seconds;
        return limit != 0 && stalled >= limit;
    }

private:
    uint64_t last_tick;
    uint32_t stalled = 0;
};

struct Resolution {
    uint32_t width;
    uint32_t height;
    bool operator==(const Resolution&) const = default;
};

/// NHLPORT_RENDER_RES: one of the four sizes the game may be drawn at, or nothing.
[[nodiscard]] constexpr std::optional<Resolution> ParseRenderResolution(std::string_view text) {
    if (text == "1280x720") {
        return Resolution{1280, 720};
    }
    if (text == "1920x1080") {
        return Resolution{1920, 1080};
    }
    if (text == "2560x1440") {
        return Resolution{2560, 1440};
    }
    if (text == "3840x2160") {
        return Resolution{3840, 2160};
    }
    return std::nullopt;
}

} // namespace NhlLimits
