// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdlib>
#include <memory>
#include "common/ab_switch.h"

namespace AbSwitch {

namespace detail {
std::atomic<int> side_now[kGroups] = {-1, -1};
}

namespace {

std::string Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return std::string{s};
}

bool IsLive(std::string_view name) {
    return std::find(std::begin(kLiveSwitches), std::end(kLiveSwitches), name) !=
           std::end(kLiveSwitches);
}

struct Running {
    std::vector<Spec> groups;
    std::unique_ptr<Sides> sides[kGroups];
};

Running& Get() {
    static Running running = [] {
        Running r;
        const char* value = std::getenv("NHLPORT_AB");
        r.groups = ParseGroups(value ? value : "");
        for (int g = 0; g < kGroups; ++g) {
            if (r.groups[g].valid) {
                r.sides[g] = std::make_unique<Sides>(r.groups[g]);
                detail::side_now[g].store(0, std::memory_order_relaxed);
            }
        }
        return r;
    }();
    return running;
}

} // namespace

Spec ParseSpec(std::string_view value) {
    Spec spec;
    std::string_view list = value;
    if (const auto colon = value.rfind(':'); colon != std::string_view::npos) {
        list = value.substr(0, colon);
        const std::string when = Trim(value.substr(colon + 1));
        if (when == "play") {
            spec.per_return = true;
        } else if (!when.empty()) {
            char* end = nullptr;
            const double seconds = std::strtod(when.c_str(), &end);
            if (end == when.c_str() || *end != '\0' || !(seconds >= 1.0) || seconds > 3600.0) {
                return spec; // malformed: no test
            }
            spec.period_s = seconds;
        }
    }
    size_t start = 0;
    while (start <= list.size()) {
        const size_t comma = list.find(',', start);
        const auto part = list.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                                             : comma - start);
        const std::string name = Trim(part);
        if (!name.empty()) {
            auto& target = IsLive(name) ? spec.names : spec.rejected;
            if (std::find(target.begin(), target.end(), name) == target.end()) {
                target.push_back(name);
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    spec.valid = !spec.names.empty();
    return spec;
}

std::vector<Spec> ParseGroups(std::string_view value) {
    std::vector<Spec> out;
    size_t start = 0;
    while (start <= value.size() && static_cast<int>(out.size()) < kGroups) {
        const size_t semi = value.find(';', start);
        out.push_back(ParseSpec(value.substr(
            start, semi == std::string_view::npos ? std::string_view::npos : semi - start)));
        if (semi == std::string_view::npos) {
            break;
        }
        start = semi + 1;
    }
    out.resize(kGroups);
    // a switch in two groups stays in the first
    for (auto& name : out[0].names) {
        auto& second = out[1].names;
        second.erase(std::remove(second.begin(), second.end(), name), second.end());
    }
    out[1].valid = out[1].valid && !out[1].names.empty();
    return out;
}

void Sides::Tick(double now_s) noexcept {
    if (now_s < 0) {
        return;
    }
    if (per_return) {
        if (const unsigned n = returns.load(std::memory_order_relaxed); n != seen_returns) {
            seen_returns = n;
            change_at = now_s + kAfterReturn; // a second return meanwhile starts the wait again
        } else if (change_at >= 0 && now_s >= change_at) {
            change_at = -1.0;
            side.store(1 - Side(), std::memory_order_relaxed);
        }
        return;
    }
    const auto segment = static_cast<unsigned long long>(now_s / period_s);
    side.store(static_cast<int>(segment & 1), std::memory_order_relaxed);
}

void Sides::OnFlipRate(int rate) noexcept {
    const int previous = last_rate.exchange(rate, std::memory_order_relaxed);
    if (!per_return || rate != 0 || previous <= 0) {
        return;
    }
    returns.fetch_add(1, std::memory_order_relaxed);
}

int Slot(std::string_view name) {
    const auto& groups = Get().groups;
    for (int g = 0; g < kGroups; ++g) {
        const auto& names = groups[g].names;
        if (groups[g].valid && std::find(names.begin(), names.end(), name) != names.end()) {
            return g;
        }
    }
    return -1;
}

int CurrentSide(int group) {
    return group >= 0 && group < kGroups ? detail::side_now[group].load(std::memory_order_relaxed)
                                         : -1;
}

void Tick(double now_s) {
    auto& r = Get();
    for (int g = 0; g < kGroups; ++g) {
        if (r.sides[g]) {
            r.sides[g]->Tick(now_s);
            detail::side_now[g].store(r.sides[g]->Side(), std::memory_order_relaxed);
        }
    }
}

void OnFlipRate(int rate) {
    auto& r = Get();
    for (int g = 0; g < kGroups; ++g) {
        if (r.sides[g]) {
            r.sides[g]->OnFlipRate(rate);
            detail::side_now[g].store(r.sides[g]->Side(), std::memory_order_relaxed);
        }
    }
}

const std::vector<Spec>& ActiveGroups() {
    return Get().groups;
}

const Spec& ActiveSpec() {
    return Get().groups[0];
}

} // namespace AbSwitch
