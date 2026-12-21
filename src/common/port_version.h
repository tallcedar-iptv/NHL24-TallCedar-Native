// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Version of the NHL 24 PC port (shown in the window title and the launcher).
// Tallcedar-native build version: HajDEO v0.9.5 base + hilals v1.0.2 features + VRAM reclaim.
// Must stay numeric X.Y.Z[a-z]* (CMakeLists.txt regex parses this line for the version resource).
#define NHLPORT_VERSION_MAJOR 1
#define NHLPORT_VERSION_MINOR 1
#define NHLPORT_VERSION_PATCH 0
#define NHLPORT_VERSION "1.1.0"
#define NHLPORT_TITLE "NHL24 PC v" NHLPORT_VERSION
