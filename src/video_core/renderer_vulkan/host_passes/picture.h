// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "core/emulator_settings.h"

// Frame generation only (GPU.frame_gen = "dlss"): each option is off by default and changes only
// the picture. Taken from NHL 24 Icehouse (Puck Peak, December 2026), GPL-2.0-or-later.
namespace Vulkan::HostPasses::FrameGen {
bool LoaderActive();
} // namespace Vulkan::HostPasses::FrameGen

namespace Vulkan::HostPasses::Picture {

/// DLSS Frame Generation at present.
inline bool DlssFg() {
    return EmulatorSettings.GetFrameGen() == "dlss";
}

/// The transform-feedback capture, velocity and depth passes run only after Streamline's loader
/// actually started; with the switch off or the DLLs missing the device stays today's.
inline bool MotionInputs() {
    return DlssFg() && FrameGen::LoaderActive();
}

/// With Streamline active the guest leaves this range free so CUDA has room below 1 TB.
constexpr unsigned long long CudaWindowBase = 0x8000000000ULL;
constexpr unsigned long long CudaWindowEnd = 0xF000000000ULL;

inline bool CudaWindow() {
    return MotionInputs();
}

} // namespace Vulkan::HostPasses::Picture
