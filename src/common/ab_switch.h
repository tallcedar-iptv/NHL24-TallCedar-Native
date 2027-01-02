// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport: one game as a fair test. NHLPORT_AB=<switch>[,<switch>...][:<seconds>|:play] turns the
// named switches off and on together, in turn: every <seconds> (60 by default), or with ":play"
// kAfterReturn seconds after every return to play (the game sets 60 Hz again after 30 Hz). Not at
// the return itself: keeping textures works during the replay before a face-off, so the side must
// be the same from there until the freeze is over. The side that is on goes into
// nhl24_frames.csv (column ab_side: -1 no test, 0 off, 1 on). A second group after ';' runs its
// own test beside the first (column ab_side2), e.g. "A,B:play;C:60". Unset, every switch keeps its
// own value. Only switches that are safe to change while the game runs take part (kLiveSwitches);
// any other name is ignored and named once in nhl24_diag.log.

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

namespace AbSwitch {

/// Switches that may change while running. Each reads its value through On() on every use.
inline constexpr std::string_view kLiveSwitches[] = {
    "NHLPORT_TC_KEEP_RETURN",
    "NHLPORT_TC_PARALLEL_COPY",
    "NHLPORT_GPU_THREAD_PRIORITY",
};

struct Spec {
    std::vector<std::string> names;    ///< accepted (live) switch names
    std::vector<std::string> rejected; ///< listed but not safe to change while running
    double period_s = 60.0;
    bool per_return = false;
    bool valid = false; ///< the variable was set and named at least one live switch
};

/// Parses one group of NHLPORT_AB. Empty or malformed: valid = false.
Spec ParseSpec(std::string_view value);

inline constexpr int kGroups = 2;
/// ":play": seconds after a return to play before the side changes (the face-off is over by then).
inline constexpr double kAfterReturn = 5.0;
/// Parses the whole value: up to kGroups groups split by ';'. A switch named in two groups stays
/// in the first.
std::vector<Spec> ParseGroups(std::string_view value);

/// Which side is on, from the clock or from the returns to play. Thread safe; lock free.
class Sides {
public:
    explicit Sides(const Spec& spec) : per_return{spec.per_return}, period_s{spec.period_s} {}
    /// Present thread, once a frame: time since the start in seconds.
    void Tick(double now_s) noexcept;
    /// Guest thread: sceVideoOutSetFlipRate(rate). 0 after another rate = a return to play.
    void OnFlipRate(int rate) noexcept;
    [[nodiscard]] int Side() const noexcept {
        return side.load(std::memory_order_relaxed);
    }
    [[nodiscard]] unsigned Returns() const noexcept {
        return returns.load(std::memory_order_relaxed);
    }

private:
    const bool per_return;
    const double period_s;
    std::atomic<int> side{0};
    std::atomic<int> last_rate{-1};
    std::atomic<unsigned> returns{0};
    unsigned seen_returns = 0;    ///< Tick only
    double change_at = -1.0;      ///< Tick only: when the side changes, or -1
};

/// Which group runs this switch (0 or 1), or -1 (not listed, or NHLPORT_AB unset).
int Slot(std::string_view name);

/// The value a switch has now: its own value without a test, else the test's side.
inline bool On(int slot, bool own_value);

/// Side of a group now: -1 without a test, 0 off, 1 on.
int CurrentSide(int group = 0);

/// Hooks for the present thread and sceVideoOutSetFlipRate. Cheap when no test runs.
void Tick(double now_s);
void OnFlipRate(int rate);

/// The parsed groups (read once), for the log header. Always kGroups entries.
const std::vector<Spec>& ActiveGroups();
/// The first group.
const Spec& ActiveSpec();

namespace detail {
extern std::atomic<int> side_now[kGroups]; ///< -1 without a test
}

inline bool On(int slot, bool own_value) {
    if (slot < 0 || slot >= kGroups) {
        return own_value;
    }
    return detail::side_now[slot].load(std::memory_order_relaxed) == 1;
}

} // namespace AbSwitch
