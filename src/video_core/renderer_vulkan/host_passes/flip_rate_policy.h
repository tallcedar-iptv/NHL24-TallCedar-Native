// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Overtime Native: automatic flip rate (GPU.flip_rate_auto). The decisions are free of Vulkan and
// settings; driver.cpp feeds them once per presented frame and uses the same answer for the whole
// frame.

#include <cstdint>

namespace Vulkan::HostPasses::FlipRate {

enum class Rate : uint8_t {
    Full60,
    Half30,
};

inline constexpr uint32_t LightMaxDraws = 600;
inline constexpr uint32_t HeavyMinDraws = 800;
inline constexpr double SwitchHoldSeconds = 0.30;

// Automatic rate is made for a 60 Hz display: 60 is every vblank and 30 is every second one.
// With any other limit the automatic rate stays off and the old settings rule.
[[nodiscard]] constexpr bool AutoRateApplies(uint32_t vblank_hz) {
    return vblank_hz == 60;
}

struct Decision {
    Rate rate = Rate::Full60;
    bool switched = false; // log once per change, never per frame
};

class Policy {
public:
    struct Config {
        uint32_t light_max_draws = LightMaxDraws;
        uint32_t heavy_min_draws = HeavyMinDraws;
        double hold_seconds = SwitchHoldSeconds;
    };

    Policy() = default;
    explicit Policy(Config config) : m_config(config) {}

    // request: value passed to sceVideoOutSetFlipRate (0 = 60 Hz, 1 = 30 Hz, 2 = 20 Hz)
    // draws: draws of the newest frame (DebugState raw per-frame count)
    // now_s: monotonic time in seconds
    Decision Update(int request, uint32_t draws, double now_s) {
        if (request == 0) {
            m_direction = Direction::None;
            return Set(Rate::Full60);
        }
        if (request != 1) {
            // Request 2 (20 Hz) and any other request: automatic only chooses 60 or 30, so stay
            // at the closest slower rate (30); it never opens a 20 Hz request to 60.
            m_direction = Direction::None;
            return Set(Rate::Half30);
        }

        if (m_rate == Rate::Full60) {
            if (draws >= m_config.heavy_min_draws) {
                if (m_direction != Direction::ToHalf) {
                    m_direction = Direction::ToHalf;
                    m_since = now_s;
                }
                if (now_s - m_since >= m_config.hold_seconds) {
                    m_direction = Direction::None;
                    return Set(Rate::Half30);
                }
            } else {
                m_direction = Direction::None;
            }
        } else {
            if (draws <= m_config.light_max_draws) {
                if (m_direction != Direction::ToFull) {
                    m_direction = Direction::ToFull;
                    m_since = now_s;
                }
                if (now_s - m_since >= m_config.hold_seconds) {
                    m_direction = Direction::None;
                    return Set(Rate::Full60);
                }
            } else {
                m_direction = Direction::None;
            }
        }
        return {m_rate, false};
    }

    [[nodiscard]] Rate Current() const {
        return m_rate;
    }

private:
    enum class Direction : uint8_t {
        None,
        ToHalf,
        ToFull,
    };

    Decision Set(Rate next) {
        const bool switched = next != m_rate;
        m_rate = next;
        return {m_rate, switched};
    }

    Config m_config;
    Rate m_rate = Rate::Full60;
    Direction m_direction = Direction::None;
    double m_since = 0.0;
};

} // namespace Vulkan::HostPasses::FlipRate
